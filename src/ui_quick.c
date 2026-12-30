/* ui_quick.c: Quick look, the metadata sheet and the batch image convert (see ui_quick.h and
 * docs/plans/m14-quick-look.md).
 *
 * Quick look shows one item of a tab at a time over the window. The arrows move the focus and the selection of
 * the tab, so the list shows the same item after the close. The kind of the item (quick.c) chooses the view: a
 * picture, the sound player, a font sample, the entries of an archive, the start of a text, or the preview handler
 * of the system (src/plat/win/quick.c) for PDF, Office and the other types that have one. */
#include "plat/plat_text.h"
#include "ui_quick.h"
#include "doc_preview.h"
#include "ui_plugins.h"
#include "ui_seeds.h"
#include "ui_commands.h"
#include "quick.h"
#include "facts.h"
#include "arcview.h"
#include "ops.h"
#include "icons.h"
#include "plat/plat_quick.h"
#include "plat/plat_file.h"
#include "plat/plat_sync.h"
#include "plat/plat_fileop.h"
#include "plat/plat_ui.h"
#include "pics.h"
#include "ui_pics.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TEXT_MAX (256u * 1024u)   /* the start of a text that Quick look shows */
#define TEXT_LINES 2000
#define IC_PAUSE 0xE769
#define IC_FONT 0xE8D2

/* ---- state ---------------------------------------------------------------------------------------------------- */

static struct {
    bool open;
    uint32_t tab;                 /* the tab of the items (0: one path from a command, no arrows) */
    uint64_t id;                  /* the entry shown */
    bool loaded;                  /* the content below is for id */
    uint64_t loaded_id;
    wchar_t item[ADDR_MAX];       /* the item (in an archive: its path in the archive) */
    wchar_t path[ADDR_MAX];       /* the file that is read (in an archive: the extracted copy) */
    char path8[ADDR_MAX * 3];
    char name[NAME_MAX_U8];
    QkKind kind;
    bool is_dir;
    bool waiting;                 /* an archive entry: its copy is extracted now */
    bool info_only;               /* remote, online-only or in an archive: the icon and the facts only */
    char *text;                   /* QK_TEXT: the lines, each one ends with a NUL */
    int *lines, nlines;
    bool text_cut;                /* the file is longer than what shows */
    uint64_t size, mtime;         /* of the file, for the previews and the facts */
    uint32_t attrs;
    char au_title[256], au_artist[256], au_album[256];
    bool handler_tried, handler_on;
    BareRect body;                /* the content area, from the last frame */
    bool probe;                   /* others_open asks app_sheet_open: Quick look counts as closed */
} Q;

#define MF 16
static struct {
    bool open, focus;
    wchar_t path[ADDR_MAX];
    char name[NAME_MAX_U8];
    QkKind kind;
    const QkField *f[MF];
    int n;
    char val[MF][256], shown[MF][256];
    bool can[MF];
    bool read_only;
    char err[256];
} M;

static struct {
    bool open, focus, running;
    uint32_t tab;
    wchar_t **items;
    int n, skipped;
    int fmt;                      /* QkFormat */
    bool resize;                  /* opened as :image resize */
    char size[32], quality[8];
    char err[200];
    /* the job */
    QkSize sz;
    int q;
    PlatThread *th;
    PlatLock lock;
    PlatAtomic cancel;
    int done, failed;             /* under lock */
    wchar_t **made;
    int nmade;
    bool finished;
} C;

static bool others_open(void) {
    Q.probe = true;
    bool r = app_sheet_open();
    Q.probe = false;
    return r;
}

bool ui_quick_open_now(void) { return !Q.probe && (Q.open || M.open || C.open); }

/* ---- fonts ------------------------------------------------------------------------------------------------------- */

static BareFont mono_font(void) {
    static BareFont mono;
    static bool tried;
    if (!tried) {
        tried = true;
        mono = app_load_system_font(L"CascadiaMono.ttf", NULL, NULL);
        if (!mono) mono = app_load_system_font(L"consola.ttf", NULL, NULL);
    }
    return mono ? mono : BARE_MONO;
}

/* Fonts from files stay loaded (Bare frees no font): the last ones are kept by path, so a second look loads none. */
static BareFont font_of(const char *path8) {
    static struct { char path[ADDR_MAX * 3]; BareFont f; } cache[24];
    static int next;
    for (int i = 0; i < (int)countof(cache); i++)
        if (cache[i].path[0] && strcmp(cache[i].path, path8) == 0) return cache[i].f;
    BareFont f = bare_font_load(path8);
    snprintf(cache[next].path, sizeof cache[next].path, "%s", path8);
    cache[next].f = f;
    next = (next + 1) % (int)countof(cache);
    return f;
}

/* ---- the content of an item ----------------------------------------------------------------------------------- */

static void content_free(void) {
    if (Q.handler_on || Q.handler_tried) plat_qprev_close();
    plat_audio_close();
    free(Q.text);
    free(Q.lines);
    Q.text = NULL;
    Q.lines = NULL;
    Q.nlines = 0;
    Q.text_cut = false;
    Q.handler_tried = Q.handler_on = false;
    Q.au_title[0] = Q.au_artist[0] = Q.au_album[0] = 0;
    Q.waiting = Q.info_only = false;
    Q.loaded = false;
}

/* The start of the file as lines of UTF-8, when it looks like text. */
static bool text_load(void) {
    PlatFile *f = plat_file_open(Q.path, PLAT_OPEN_READ | PLAT_SHARE_ALL | PLAT_OPEN_SEQUENTIAL);
    if (!f) return false;
    uint8_t *b = (uint8_t *)malloc(TEXT_MAX);
    uint32_t total = 0, got = 0;
    while (b && total < TEXT_MAX && plat_file_read(f, b + total, TEXT_MAX - total, &got) && got) total += got;
    uint64_t size = 0;
    plat_file_size(f, &size);
    plat_file_close(f);
    if (!b || !quick_looks_text(b, total)) { free(b); return false; }
    /* to UTF-8 */
    char *u8 = NULL;
    int len = 0;
    if (total >= 2 && ((b[0] == 0xFF && b[1] == 0xFE) || (b[0] == 0xFE && b[1] == 0xFF))) {
        int n = (int)(total - 2) / 2;
        wchar_t *w = (wchar_t *)malloc(((size_t)n + 1) * sizeof *w);
        u8 = (char *)malloc((size_t)n * 3 + 1);
        if (w && u8) {
            for (int i = 0; i < n; i++) {
                uint8_t lo = b[2 + i * 2], hi = b[3 + i * 2];
                w[i] = b[0] == 0xFF ? (wchar_t)(lo | (hi << 8)) : (wchar_t)(hi | (lo << 8));
            }
            w[n] = 0;
            u8_from_w(u8, n * 3 + 1, w, n);
            len = (int)strlen(u8);
        }
        free(w);
    } else {
        int skip = total >= 3 && b[0] == 0xEF && b[1] == 0xBB && b[2] == 0xBF ? 3 : 0;
        len = (int)total - skip;
        u8 = (char *)malloc((size_t)len + 1);
        if (u8) { memcpy(u8, b + skip, (size_t)len); u8[len] = 0; }
    }
    free(b);
    if (!u8) return false;
    /* tabs become four spaces; each line ends with a NUL */
    int tabs = 0;
    for (int i = 0; i < len; i++) tabs += u8[i] == '\t';
    Q.text = (char *)malloc((size_t)len + (size_t)tabs * 3 + 2);
    Q.lines = (int *)malloc(sizeof(int) * TEXT_LINES);
    if (!Q.text || !Q.lines) { free(u8); return false; }
    int o = 0;
    Q.nlines = 0;
    Q.lines[Q.nlines++] = 0;
    for (int i = 0; i < len; i++) {
        char c = u8[i];
        if (c == '\r') continue;
        if (c == '\n') {
            Q.text[o++] = 0;
            if (Q.nlines == TEXT_LINES) { Q.text_cut = true; break; }
            Q.lines[Q.nlines++] = o;
            continue;
        }
        if (c == '\t') { memcpy(Q.text + o, "    ", 4); o += 4; continue; }
        Q.text[o++] = c;
    }
    Q.text[o] = 0;
    if (size > total) Q.text_cut = true;
    free(u8);
    Q.kind = QK_TEXT;
    return true;
}

static void sound_tags(void) {
    PlatProps *p = plat_props_open(Q.path, false);
    if (!p) return;
    plat_props_get(p, "System.Title", Q.au_title, sizeof Q.au_title);
    plat_props_get(p, "System.Music.Artist", Q.au_artist, sizeof Q.au_artist);
    plat_props_get(p, "System.Music.AlbumTitle", Q.au_album, sizeof Q.au_album);
    plat_props_close(p);
}

static void load(Tab *t, const FsEntry *e) {
    content_free();
    Q.loaded = true;
    Q.loaded_id = Q.id;
    if (e) {
        tab_entry_path(t, e, Q.item, ADDR_MAX);
        snprintf(Q.name, sizeof Q.name, "%s", e->name);
        Q.is_dir = fs_is_dir(e);
    }
    wcscpy(Q.path, Q.item);
    Q.kind = quick_kind(Q.item, Q.is_dir);
    if (t && t->remote) Q.info_only = true;
    if (e && (e->attrs & (FS_ATTR_OFFLINE | FS_ATTR_RECALL))) Q.info_only = true;   /* a read would download it */
    if (t && t->arc && e && !Q.is_dir) {   /* an entry in an archive: its copy, once it is extracted */
        const wchar_t *copy = ui_arc_preview_path(t, e);
        if (copy && wcslen(copy) < ADDR_MAX) wcscpy(Q.path, copy);
        else if (ui_arc_preview_busy(t, e)) { Q.waiting = true; Q.loaded = false; return; }
        else Q.info_only = true;
    }
    u8_from_w(Q.path8, sizeof Q.path8, Q.path, -1);
    PlatStat st;
    Q.size = e ? e->size : 0;
    Q.mtime = e ? e->mtime : 0;
    Q.attrs = e ? e->attrs : 0;
    if (!e && plat_stat(Q.path, &st)) { Q.size = st.size; Q.mtime = st.written; Q.attrs = st.attrs; }
    if (Q.info_only || Q.is_dir) return;
    switch (Q.kind) {
    case QK_TEXT:
        if (!text_load()) Q.kind = QK_OTHER;
        break;
    case QK_AUDIO:
        sound_tags();
        plat_audio_open(Q.path, true);
        break;
    case QK_OTHER:   /* no handler: maybe text */
        if (!plat_qprev_available(Q.path) && !text_load()) Q.kind = QK_OTHER;
        break;
    default: break;
    }
}

/* ---- open, close and move -------------------------------------------------------------------------------------- */

static void quick_close(void) {
    content_free();
    Q.open = false;
}

static void quick_show(Tab *t, const FsEntry *e, const wchar_t *path) {
    content_free();
    memset(Q.item, 0, sizeof Q.item);
    Q.open = true;
    Q.tab = t && e ? t->uid : 0;
    Q.id = e ? e->id : 0;
    Q.is_dir = false;
    Q.name[0] = 0;
    if (!e && path) {
        wcsncpy(Q.item, path, ADDR_MAX - 1);
        u8_for_view(Q.name, sizeof Q.name, path_leaf(path));
        Q.is_dir = plat_attrs(path) != PLAT_ATTR_INVALID && (plat_attrs(path) & FS_ATTR_DIR);
    }
    app.menu = MENU_NONE;
    app_end_edit();
}

static void quick_move(int d, bool to_end) {
    Tab *t = Q.tab ? app_tab_by_uid(Q.tab) : NULL;
    if (!t || !tab_lists(t)) return;
    int n = tab_count(t), p = tab_find(t, Q.id);
    if (p < 0 || n <= 0) return;
    int q = to_end ? (d < 0 ? 0 : n - 1) : p + d;
    if (q < 0 || q >= n || q == p) return;
    const FsEntry *e = tab_at(t, q);
    tab_select_none(t);
    tab_select(t, e->id, true);
    t->focus = e->id;
    t->anchor = q;
    t->reveal = true;
    Q.id = e->id;
}

/* ---- the views --------------------------------------------------------------------------------------------- */

static void line(const char *text, float size, BareColor color, bool bold) {
    bare_text(text, .font = app.font, .size = size, .color = color, .weight = bold ? BARE_SEMIBOLD : BARE_REGULAR,
              .shadow = L.text_shadow);
}

static void centered_note(uint32_t icon, const char *text) {
    bare_column(.width = BARE_GROW, .height = BARE_GROW, .align = BARE_CENTER, .justify = BARE_CENTER, .gap = 12) {
        if (icon) ui_icon(icon, 40, L.faint);
        bare_text(text, .font = app.font, .size = L.font, .color = L.muted, .align = BARE_CENTER, .shadow = L.text_shadow);
    }
}

static void fit_box(float bw, float bh, float iw, float ih, float *w, float *h) {
    if (iw < 1 || ih < 1) { *w = bw; *h = bh; return; }
    float k = bw / iw < bh / ih ? bw / iw : bh / ih;
    if (k > 1 && iw * 1.0f < bw * 0.25f) k = k > 4 ? 4 : k;   /* small pictures grow, but not more than 4 times */
    *w = iw * k;
    *h = ih * k;
}

static void view_picture(void) {
    float k = bare_pixel_scale();
    float bw = Q.body.w > 40 ? Q.body.w : 800, bh = Q.body.h > 40 ? Q.body.h : 500;
    int dw = ((int)(bw * k) + 63) / 64 * 64;
    BareImage img = 0;
    bool own = pics_class_of(Q.path) != PIC_PLAIN && Q.kind == QK_IMAGE, failed;
    if (own) failed = ui_copy_picture(Q.path, dw, 0, &img) == UI_PIC_NONE;
    else {
        img = bare_picture(Q.path8, .width = dw);    /* also moving pictures and videos */
        failed = !img && bare_picture_failed(Q.path8, (BarePictureOptions){ .width = dw });
        if (failed) failed = ui_copy_picture(Q.path, dw, 0, &img) == UI_PIC_NONE;
    }
    char ext[16];
    pics_ext(Q.path, ext, sizeof ext);
    if (own && failed) {                             /* no picture: its text, or the preview handler of the system */
        if (!pics_can_be_text(ext) || !text_load()) Q.kind = QK_OTHER;
        bare_wake();
        return;
    }
    bare_column(.width = BARE_GROW, .height = BARE_GROW, .align = BARE_CENTER, .justify = BARE_CENTER) {
        if (img) {
            BareVec2 s = bare_image_size(img);
            float w, h;
            fit_box(bw, bh, s.x / k, s.y / k, &w, &h);
            if (own) ui_pic_whole(img, w, h, ext, 2);
            else bare_box(.width = w, .height = h, .image = img, .radius = L.liquid ? 10.0f : 2.0f,
                          .shadow = { 0, 8, 24, 0, BARE_RGBA(0, 0, 0, 70) });
        } else if (failed) {
            centered_note(IC_PICTURES, "Couldn't show this picture.");
        } else {
            centered_note(0, "Loading the picture\xE2\x80\xA6");
        }
    }
}

static void fmt_clock(char *out, int cap, int64_t ms) {
    int64_t s = ms / 1000;
    if (s >= 3600) snprintf(out, (size_t)cap, "%d:%02d:%02d", (int)(s / 3600), (int)(s / 60 % 60), (int)(s % 60));
    else snprintf(out, (size_t)cap, "%d:%02d", (int)(s / 60), (int)(s % 60));
}

static void view_sound(void) {
    PlatAudioState st = plat_audio_state();
    if (st.playing) bare_wake_in(0.25f);
    else if (!st.loaded && !st.failed) bare_wake_in(0.2f);
    /* the cover art that the user chose, the cover in the file, or a cover next to it or from the internet */
    static wchar_t seen[ADDR_MAX];
    static PlatStat st_seen;
    static bool have_st;
    if (wcscmp(seen, Q.path)) {
        wcscpy(seen, Q.path);
        have_st = plat_stat(Q.path, &st_seen);
    }
    BareImage cover = have_st ? ui_song_picture(Q.path, st_seen.size, st_seen.written, false, 512, 512) : 0;
    bare_column(.width = BARE_GROW, .height = BARE_GROW, .align = BARE_CENTER, .justify = BARE_CENTER, .gap = 14) {
        bare_stack(.width = 240, .height = 240, .align = BARE_CENTER, .radius = 14, .color = L.field, .clip = true) {
            if (cover) bare_box(.width = 240, .height = 240, .image = cover, .image_fit = BARE_FIT_COVER);
            else ui_icon(IC_MUSIC, 64, L.faint);
        }
        line(Q.au_title[0] ? Q.au_title : Q.name, 18, L.text, true);
        char by[600];
        snprintf(by, sizeof by, "%s%s%s", Q.au_artist, Q.au_artist[0] && Q.au_album[0] ? "  \xC2\xB7  " : "", Q.au_album);
        if (by[0]) line(by, L.font, L.muted, false);
        if (st.failed) {
            line(W_OS " can't play this sound file.", L.font, L.danger, false);
        } else {
            char a[32], b[32], t[80];
            fmt_clock(a, sizeof a, st.pos_ms);
            fmt_clock(b, sizeof b, st.len_ms);
            snprintf(t, sizeof t, "%s / %s", a, b);
            bare_row(.width = 420, .gap = 12, .align = BARE_CENTER) {
                if (ui_icon_button(BARE_ID("ql_play"), st.playing ? IC_PAUSE : IC_PLAY, st.loaded,
                                   st.playing ? "Pause" : "Play").clicked)
                    plat_audio_play(!st.playing);
                float frac = st.len_ms > 0 ? (float)st.pos_ms / (float)st.len_ms : 0;
                bare_stack(.id = BARE_ID("ql_seek"), .width = BARE_GROW, .height = 18, .align = BARE_CENTER,
                           .a11y = { .role = BARE_ROLE_SLIDER, .label = "Position" }) {
                    BareRect r = bare_this().rect;
                    if (bare_this().clicked && st.len_ms > 0 && r.w > 0) {
                        float x = (bare_mouse().x - r.x) / r.w;
                        if (x < 0) x = 0;
                        if (x > 1) x = 1;
                        plat_audio_seek((int64_t)(x * (float)st.len_ms));
                    }
                    bare_box(.width = BARE_GROW, .height = 4, .radius = 2, .color = L.track);
                    bare_row(.width = BARE_GROW, .height = 4) {
                        bare_box(.width = BARE_PERCENT(frac * 100.0f), .height = 4, .radius = 2, .color = L.accent);
                    }
                }
                bare_text(t, .font = app.font, .size = 12, .color = L.muted, .nowrap = true);
            }
        }
    }
}

static void view_font(void) {
    BareFont f = font_of(Q.path8);
    if (!f) { centered_note(IC_FONT, "Couldn't read this font."); return; }
    static const float sizes[] = { 12, 16, 24, 36, 48, 72 };
    bare_column(.id = BARE_ID("ql_font"), .width = BARE_GROW, .height = BARE_GROW, .scroll = BARE_SCROLL_Y, .padding = 24,
                .gap = 14, .clip = true) {
        bare_text("ABCDEFGHIJKLMNOPQRSTUVWXYZ", .font = f, .size = 40, .color = L.text);
        bare_text("abcdefghijklmnopqrstuvwxyz", .font = f, .size = 40, .color = L.text);
        bare_text("0123456789 .,:;!?&@#%()[]", .font = f, .size = 40, .color = L.text);
        bare_box(.width = BARE_GROW, .height = 1, .color = L.hairline);
        for (int i = 0; i < (int)countof(sizes); i++) {
            char px[16];
            snprintf(px, sizeof px, "%d", (int)sizes[i]);
            bare_row(.width = BARE_GROW, .gap = 14, .align = BARE_CENTER) {
                bare_row(.width = 28) { bare_text(px, .font = app.font, .size = 11, .color = L.faint); }
                bare_text("The quick brown fox jumps over the lazy dog.", .font = f, .size = sizes[i], .color = L.text,
                          .nowrap = true);
            }
        }
    }
}

static void view_text(void) {
    BareFont mono = mono_font();
    float rh = 19;
    bare_column(.id = BARE_ID("ql_text"), .width = BARE_GROW, .height = BARE_GROW, .scroll = BARE_SCROLL_BOTH, .padding = 14,
                .radius = L.liquid ? 12.0f : 4.0f, .color = L.field, .border = 1, .border_color = L.hairline,
                .a11y = { .role = BARE_ROLE_TEXT, .label = "Text" }) {
        bare_visible(i, Q.nlines, rh) {
            bare_row(.height = rh, .align = BARE_CENTER) {
                bare_text(Q.text + Q.lines[i], .font = mono, .size = 13, .color = L.text, .nowrap = true);
            }
        }
        if (Q.text_cut)
            bare_text("Quick look shows the start of this file. Open it to see all of it.", .font = app.font, .size = 12,
                      .color = L.faint);
    }
}

static void view_archive(void) {
    arcview_touch(Q.path);
    ArcView *v = arcview_find(Q.path, true);
    if (!v || v->state == AV_LISTING) { bare_wake_in(0.2f); centered_note(IC_ZIP, "Reading the archive\xE2\x80\xA6"); return; }
    if (v->state == AV_LOCKED) { centered_note(IC_LOCK, "This archive has a password. Open it to enter the password."); return; }
    if (v->state == AV_FAILED) { centered_note(IC_WARN, "Couldn't read this archive."); return; }
    char head[200], unpacked[48];
    AvStats sum;
    arcview_stats(v, L"", &sum);
    fmt_size(unpacked, sizeof unpacked, sum.total_size);
    int k = snprintf(head, sizeof head, sum.files == 1 ? "1 file" : "%d files", sum.files);
    if (sum.dirs) k += snprintf(head + k, sizeof head - (size_t)k, sum.dirs == 1 ? "  \xC2\xB7  1 folder" : "  \xC2\xB7  %d folders", sum.dirs);
    k += snprintf(head + k, sizeof head - (size_t)k, "  \xC2\xB7  %s extracted", unpacked);
    if (sum.encrypted) snprintf(head + k, sizeof head - (size_t)k, "  \xC2\xB7  Password needed");
    line(head, 12, L.muted, false);
    float rh = 26;
    bare_column(.id = BARE_ID("ql_arc"), .width = BARE_GROW, .height = BARE_GROW, .scroll = BARE_SCROLL_Y, .padding = 6,
                .radius = L.liquid ? 12.0f : 4.0f, .color = L.field, .border = 1, .border_color = L.hairline,
                .a11y = { .role = BARE_ROLE_LIST, .label = "Items in the archive" }) {
        bare_visible(i, v->count, rh) {
            const AvEntry *a = &v->ents[i];
            char name[ADDR_MAX * 3], size[32] = "";
            u8_for_view(name, sizeof name, a->path);
            if (!a->is_dir) fmt_size(size, sizeof size, a->size);
            bare_row(.height = rh, .width = BARE_GROW, .gap = 8, .align = BARE_CENTER, .pad = { 0, 8, 0, 8 }) {
                ui_icon(a->is_dir ? IC_FOLDER : a->encrypted ? IC_LOCK : IC_DOC, 13, L.muted);
                bare_row(.width = BARE_GROW, .clip = true) {
                    bare_text(name, .font = app.font, .size = 12.5f, .color = L.text, .nowrap = true, .ellipsis = true);
                }
                bare_text(size, .font = app.font, .size = 12, .color = L.muted, .nowrap = true);
            }
        }
    }
}

static void view_info(Tab *t, const FsEntry *e) {
    BareImage big = 0;
    if (e && Q.is_dir && t) big = icons_for_entry(t, e, 128);
    if (!big && !Q.is_dir && !Q.waiting)
        big = bare_picture(Q.path8, .width = 256, .height = 256, .poster = true, .cached_only = Q.info_only);
    if (!big && e) big = shell_big_icon(e);
    bare_column(.width = BARE_GROW, .height = BARE_GROW, .align = BARE_CENTER, .justify = BARE_CENTER, .gap = 14) {
        if (big) bare_box(.width = 160, .height = 160, .image = big, .radius = 8);
        else ui_icon(e && L.lines ? ui_line_icon(e) : Q.is_dir ? IC_FOLDER : IC_DOC, 64, L.faint);
        line(Q.name, 18, L.text, true);
        if (Q.waiting) line("Extracting a copy from the archive\xE2\x80\xA6", L.font, L.muted, false);
        else if (Q.kind == QK_OTHER && !Q.is_dir && !Q.info_only)
            line(W_OS " has no preview for this type of file.", L.font, L.muted, false);
    }
}

/* Without a preview handler: page one or the first text from ConquerorDoc (doc_preview.c). false: it has nothing to show. */
static bool view_doc(void) {
#ifdef CONQUEROR_DOC_PREVIEW
    const DocPreview *doc = Q.size ? doc_preview(Q.path, Q.size, Q.mtime) : NULL;
    BareVec2 d = doc && doc->image ? bare_image_size(doc->image) : (BareVec2){ 0 };
    if (d.x > 0 && d.y > 0 && Q.body.w > 40 && Q.body.h > 40) {
        float k = fminf(Q.body.w / d.x, (Q.body.h - (doc->pages > 1 ? 44 : 0)) / d.y);
        bare_column(.width = BARE_GROW, .height = BARE_GROW, .align = BARE_CENTER, .justify = BARE_CENTER, .gap = 8) {
            bare_box(.width = d.x * k, .height = d.y * k, .radius = 4, .image = doc->image);
            ui_doc_pages(doc, 1);
        }
        return true;
    }
    if (doc && doc->text[0]) {
        bare_column(.id = BARE_ID("ql_doc"), .width = BARE_GROW, .height = BARE_GROW, .scroll = BARE_SCROLL_Y, .padding = 18, .radius = 8, .color = L.panel) {
            bare_text(doc->text, .font = app.font, .size = 15, .color = L.text);
        }
        return true;
    }
#endif
    return false;
}

#ifdef CONQUEROR_DOC_PREVIEW
const DocPreview *ui_doc_preview(const wchar_t *path, uint64_t size, uint64_t mtime) {
    return ui_quick_shows_doc() ? doc_preview_peek(path) : doc_preview(path, size, mtime);
}

void ui_doc_pages(const DocPreview *doc, int where) {
    if (!doc || doc->pages < 2 || !doc->image) return;
    char at[64];
    snprintf(at, sizeof at, "Page %d of %d", doc->page + 1, doc->pages);
    bare_row(.width = BARE_GROW, .height = 34, .gap = 8, .align = BARE_CENTER, .justify = BARE_CENTER) {
        if (ui_icon_button(BARE_IDI("doc_prev", where), IC_BACK, doc->page > 0, "Previous page").clicked) doc_preview_go(doc->page - 1);
        bare_text(at, .font = app.font, .size = 12, .color = L.muted, .nowrap = true, .shadow = L.text_shadow);
        if (ui_icon_button(BARE_IDI("doc_next", where), IC_FORWARD, doc->page + 1 < doc->pages, "Next page").clicked) doc_preview_go(doc->page + 1);
    }
}
#endif

bool ui_quick_shows_doc(void) {
    return Q.open && !Q.waiting && !Q.info_only && !Q.is_dir && (Q.kind == QK_PDF || Q.kind == QK_OTHER);
}

/* The preview handler: it opens once the content area has a size, and follows it. */
static void view_handler(void) {
    if (!Q.handler_tried && Q.body.w > 40 && Q.body.h > 40) {
        Q.handler_tried = true;
        float k = bare_pixel_scale();
        Q.handler_on = plat_qprev_open(Q.path, (int)(Q.body.x * k), (int)(Q.body.y * k), (int)(Q.body.w * k),
                                       (int)(Q.body.h * k));
        if (!Q.handler_on && Q.kind != QK_PDF && !text_load()) Q.kind = QK_OTHER;   /* the source of a PDF can look like text */
    }
    if (Q.kind == QK_TEXT) { view_text(); return; }
    if (!Q.handler_on && Q.handler_tried) { if (!view_doc()) view_info(NULL, NULL); return; }
    centered_note(0, Q.handler_tried ? "" : "Loading the preview\xE2\x80\xA6");
}

/* ---- the Quick look sheet ------------------------------------------------------------------------------------- */

static void quick_sheet(void) {
    Tab *t = Q.tab ? app_tab_by_uid(Q.tab) : NULL;
    const FsEntry *e = NULL;
    int pos = -1, count = 0;
    if (Q.tab) {
        if (!t || !tab_lists(t)) { quick_close(); return; }
        pos = tab_find(t, Q.id);
        if (pos < 0) { quick_close(); return; }
        e = tab_at(t, pos);
        count = tab_count(t);
    }
    if (!Q.loaded || Q.loaded_id != Q.id) load(t, e);
    bool can_meta = !Q.info_only && !Q.is_dir && !(t && t->arc) && quick_meta_kind(Q.item) != QK_OTHER;
    float W = app.win.x, H = app.win.y;
    float pw = W - 96 > 1400 ? 1400 : W - 96, ph = H - 96;
    if (pw < 320) pw = W - 16;
    if (ph < 240) ph = H - 16;
    bool close = false;
    bare_stack(.id = BARE_ID("ql_scrim"), .position = BARE_ABSOLUTE, .width = BARE_GROW, .height = BARE_GROW,
               .align = BARE_CENTER, .color = BARE_RGBA(0, 0, 0, L.liquid ? 80 : 130),
               .a11y = { .role = BARE_ROLE_DIALOG, .label = "Quick look" }) {
        if (bare_box(.id = BARE_ID("ql_outside"), .position = BARE_ABSOLUTE, .width = BARE_GROW, .height = BARE_GROW).clicked)
            close = true;
        bare_column(.id = BARE_ID("ql_panel"), .width = pw, .height = ph, .padding = 14, .gap = 10,
                    .radius = L.liquid ? 24.0f : 8.0f, .glass = L.liquid ? L.glass_menu : (BareGlass){ 0 },
                    .color = L.liquid ? BARE_CLEAR : L.bar, .border = 1, .border_color = L.edge,
                    .shadow = L.float_shadow, .animate = L.ui) {
            bare_row(.width = BARE_GROW, .height = 34, .gap = 10, .align = BARE_CENTER, .pad = { 0, 4, 0, 6 }) {
                uint32_t ic = Q.is_dir ? IC_FOLDER : Q.kind == QK_IMAGE ? IC_PICTURES : Q.kind == QK_VIDEO ? IC_VIDEO
                            : Q.kind == QK_AUDIO ? IC_MUSIC : Q.kind == QK_ARCHIVE ? IC_ZIP : Q.kind == QK_FONT ? IC_FONT : IC_DOC;
                ui_icon(ic, 16, L.accent);
                bare_row(.width = BARE_GROW, .clip = true, .gap = 10, .align = BARE_CENTER) {
                    bare_text(Q.name, .font = app.font, .size = 15, .weight = BARE_SEMIBOLD, .color = L.text, .nowrap = true,
                              .ellipsis = true, .shadow = L.text_shadow);
                    if (count > 1) {
                        char of[48];
                        snprintf(of, sizeof of, "%d of %d", pos + 1, count);
                        bare_text(of, .font = app.font, .size = 12, .color = L.faint, .nowrap = true);
                    }
                }
                if (can_meta && ui_button(BARE_ID("ql_meta"), IC_RENAME, "Edit metadata", true, false).clicked) {
                    const wchar_t *one[1] = { Q.item };
                    ui_cmd_on(UC_META, t ? t : active_tab(), one, 1);
                }
                if (ui_button(BARE_ID("ql_open"), IC_OPEN, "Open", !Q.waiting, false).clicked) {
                    const wchar_t *one[1] = { Q.item };
                    ui_cmd_on(UC_OPEN, t ? t : active_tab(), one, 1);
                }
                if (ui_icon_button(BARE_ID("ql_close"), IC_CLOSE, true, "Close (Space or Esc)").clicked) close = true;
            }
            bare_column(.id = BARE_ID("ql_body"), .width = BARE_GROW, .height = BARE_GROW, .clip = true, .gap = 8) {
                Q.body = bare_this().rect;
                if (Q.waiting || Q.info_only || Q.is_dir) view_info(t, e);
                else if (ui_plugins_preview(Q.path)) {}   /* a previewer of a plugin (ui_plugins.c) */
                else switch (Q.kind) {
                    case QK_IMAGE: case QK_VIDEO: view_picture(); break;
                    case QK_AUDIO: view_sound(); break;
                    case QK_FONT: view_font(); break;
                    case QK_ARCHIVE: view_archive(); break;
                    case QK_TEXT: view_text(); break;
                    case QK_PDF: case QK_OTHER:
                        if (plat_qprev_available(Q.path) || Q.handler_tried) view_handler();
                        else if (!view_doc()) view_info(t, e);
                        break;
                    default: view_info(t, e); break;
                }
            }
            /* the facts */
            char facts[640] = "", when[64] = "", size[32] = "", own[320] = "";
            if (e) {
                fmt_time(when, sizeof when, e->mtime);
                if (!Q.is_dir) fmt_size(size, sizeof size, e->size);
            }
            if (!Q.waiting && !Q.info_only && !Q.is_dir && Q.kind != QK_ARCHIVE) {   /* the list of an archive has its counts */
                facts_line(facts_get(Q.path, Q.size, Q.mtime, Q.attrs), own, sizeof own);
#ifdef CONQUEROR_DOC_PREVIEW
                /* also with a preview handler of the system, which does not tell the number of pages */
                const DocPreview *doc = !own[0] && Q.size && ui_quick_shows_doc() ? doc_preview(Q.path, Q.size, Q.mtime) : NULL;
                if (doc) facts_line(&doc->facts, own, sizeof own);
#endif
            }
            snprintf(facts, sizeof facts, "%s%s%s%s%s%s%s", e ? shell_type_name(e) : "", size[0] ? "  \xC2\xB7  " : "", size,
                     own[0] ? "  \xC2\xB7  " : "", own, when[0] ? "  \xC2\xB7  " : "", when);
            bare_row(.width = BARE_GROW, .gap = 10, .align = BARE_CENTER, .pad = { 0, 6, 0, 6 }) {
                bare_row(.width = BARE_GROW, .clip = true) {
                    bare_text(facts, .font = app.font, .size = 12, .color = L.muted, .nowrap = true, .ellipsis = true,
                              .shadow = L.text_shadow);
                }
            }
        }
    }
    if (close) { quick_close(); return; }
    /* the window of the preview handler covers the content area while nothing is above it */
    if (Q.handler_on) {
        float k = bare_pixel_scale();
        bool shown = !M.open && !C.open && app.menu == MENU_NONE && !others_open();
        plat_qprev_place((int)(Q.body.x * k), (int)(Q.body.y * k), (int)(Q.body.w * k), (int)(Q.body.h * k), shown);
    }
}

/* ---- metadata: write, and the undo ------------------------------------------------------------------------------ */

typedef struct MetaOld { wchar_t *path; const char *prop; char *old; } MetaOld;
typedef struct MetaUndo { MetaOld *v; int n, cap; } MetaUndo;

static void mu_free(void *ctx) {
    MetaUndo *u = (MetaUndo *)ctx;
    if (!u) return;
    for (int i = 0; i < u->n; i++) { free(u->v[i].path); free(u->v[i].old); }
    free(u->v);
    free(u);
}

static void mu_trim(MetaUndo *u, int n) {
    while (u->n > n) { u->n--; free(u->v[u->n].path); free(u->v[u->n].old); }
}

static bool mu_add(MetaUndo *u, const wchar_t *path, const char *prop, const char *old) {
    if (u->n == u->cap) {
        int cap = u->cap ? u->cap * 2 : 16;
        MetaOld *v = (MetaOld *)realloc(u->v, sizeof *v * (size_t)cap);
        if (!v) return false;
        u->v = v;
        u->cap = cap;
    }
    u->v[u->n].path = w_dup(path);
    u->v[u->n].prop = prop;
    u->v[u->n].old = _strdup(old ? old : "");
    if (!u->v[u->n].path || !u->v[u->n].old) { free(u->v[u->n].path); free(u->v[u->n].old); return false; }
    u->n++;
    return true;
}

/* Writes the values to one file and keeps the old values in u. A program that reads the file at this moment (a
 * thumbnail, the columns of the list) holds it for a short time, so a failed write runs again a few times. */
typedef enum MetaWrite { MW_OK, MW_FAILED, MW_NO_FIELD } MetaWrite;

static MetaWrite props_try(const wchar_t *path, const char *const *props, const char *const *vals, int n, MetaUndo *u) {
    PlatProps *p = plat_props_open(path, true);
    if (!p) return MW_FAILED;
    for (int i = 0; i < n; i++)
        if (!plat_props_writable(p, props[i])) { plat_props_close(p); return MW_NO_FIELD; }
    int before = u ? u->n : 0;
    /* a comment of a photo can be very long. Undo needs all of the old value: else no write */
    enum { OLD_CAP = 1 << 18 };
    char *old = u ? malloc(OLD_CAP) : NULL;
    bool ok = !u || old;
    for (int i = 0; i < n && ok; i++)
        ok = (!u || plat_props_get(p, props[i], old, OLD_CAP)) && plat_props_set(p, props[i], vals[i]) &&
             (!u || mu_add(u, path, props[i], old));
    free(old);
    if (ok) ok = plat_props_commit(p);
    plat_props_close(p);
    if (!ok && u) mu_trim(u, before);
    return ok ? MW_OK : MW_FAILED;
}

static MetaWrite props_write(const wchar_t *path, const char *const *props, const char *const *vals, int n, MetaUndo *u) {
    uint32_t a = plat_attrs(path);
    if (a == PLAT_ATTR_INVALID || (a & (PLAT_ATTR_READONLY | PLAT_ATTR_DIRECTORY))) return MW_FAILED;
    PhotoKey before = photo_identity(path);
    MetaWrite r = MW_FAILED;
    for (int k = 0; k < 6 && r == MW_FAILED; k++) {
        if (k) plat_sleep(40);
        r = props_try(path, props, vals, n, u);
    }
    if (r == MW_OK) {   /* the rating in the list changes now, not after the next read of the file */
        int stars = -1;
        for (int i = 0; i < n; i++)
            if (strcmp(props[i], "System.Rating") == 0) stars = photo_stars(atoi(vals[i]));
        photo_changed(path, before, stars);
    }
    return r;
}

/* ---- one metadata job at a time, on a worker: many files, or an undo ---- */

static struct {
    PlatThread *th;               /* NULL: no job */
    bool undo;                    /* writes the old values of u back; else writes value to items and fills u */
    bool pushed;                  /* u is in the undo list */
    bool dropped;                 /* the undo list let go of u while the job ran: the job frees it at its end */
    MetaUndo *u;
    wchar_t **items;
    int n;
    const QkField *f;
    char value[1024];
    PlatAtomic cancel, finished, done, failed, other, cloud;
} J;

static bool meta_online_only(const wchar_t *path) {   /* a write would download it */
    uint32_t a = plat_attrs(path);
    return a != PLAT_ATTR_INVALID && (a & (PLAT_ATTR_OFFLINE | PLAT_ATTR_RECALL_ON_OPEN | PLAT_ATTR_RECALL_ON_DATA_ACCESS));
}

static unsigned meta_job(void *arg) {
    (void)arg;
    bool os = plat_thread_os_begin(PLAT_APARTMENT_SINGLE);
    if (J.undo) {
        for (int i = 0; i < J.u->n && !plat_atomic_get(&J.cancel);) {
            const char *props[MF * 2], *vals[MF * 2];
            int j = i, k = 0;
            for (; j < J.u->n && wcscmp(J.u->v[j].path, J.u->v[i].path) == 0; j++)
                if (k < MF * 2) { props[k] = J.u->v[j].prop; vals[k++] = J.u->v[j].old; }
            plat_atomic_inc(props_write(J.u->v[i].path, props, vals, k, NULL) == MW_OK ? &J.done : &J.failed);
            i = j;
        }
    } else {
        for (int i = 0; i < J.n && !plat_atomic_get(&J.cancel); i++) {
            QkKind k = quick_meta_kind(J.items[i]);
            const char *props[1] = { J.f->prop }, *vals[1] = { J.value };
            if (k == QK_OTHER || !quick_field_find(J.f->name, k)) { plat_atomic_inc(&J.other); continue; }
            if (meta_online_only(J.items[i])) { plat_atomic_inc(&J.cloud); continue; }
            MetaWrite w = props_write(J.items[i], props, vals, 1, J.u);
            plat_atomic_inc(w == MW_OK ? &J.done : w == MW_NO_FIELD ? &J.other : &J.failed);
        }
    }
    if (os) plat_thread_os_end();
    plat_atomic_set(&J.finished, 1);
    app_wake();
    return 0;
}

static void job_wait(void) {
    plat_thread_join(J.th, PLAT_FOREVER);
    plat_thread_free(J.th);
    J.th = NULL;
    for (int i = 0; i < J.n; i++) free(J.items[i]);
    free(J.items);
    J.items = NULL;
    J.n = 0;
    if (J.dropped || J.undo) mu_free(J.u);
}

static void job_result(void) {
    int done = (int)J.done, failed = (int)J.failed, other = (int)J.other, cloud = (int)J.cloud;
    if (J.undo) {
        if (failed) app_toast(failed + done == 1 ? "Couldn't restore the old metadata of %d of %d file."
                                                 : "Couldn't restore the old metadata of %d of %d files.", failed, failed + done);
        else app_toast(done == 1 ? "The metadata change was undone." : "The metadata change of %d files was undone.", done);
        return;
    }
    const char *field = J.f->name;
    if (strcmp(field, "rating") == 0) {
        char st[32], left[96] = "", name[NAME_MAX_U8] = "";
        int stars = photo_stars(atoi(J.value));
        photo_stars_text(stars, st, sizeof st);
        if (J.n == 1) u8_from_w(name, sizeof name, path_leaf(J.items[0]), -1);
        if (other) snprintf(left, sizeof left, other == 1 ? "1 item can't hold a rating." : "%d items can't hold a rating.", other);
        else if (cloud) snprintf(left, sizeof left, cloud == 1 ? "1 file is only online." : "%d files are only online.", cloud);
        if (failed || (other && cloud)) {
            int rest = failed + other + cloud;
            snprintf(left, sizeof left, rest == 1 ? "1 item couldn't be changed." : "%d items couldn't be changed.", rest);
        }
        if (!done && failed) app_toast("Couldn't change the rating. The file might be read-only or open in another app.");
        else if (!done && cloud) app_toast("Couldn't change the rating because the file is only online. Download it first.");
        else if (!done) app_toast("This type of file can't hold a rating. JPEG, TIFF, HEIC, MP3, M4A and WMA files can.");
        else if (left[0] && done == 1) app_toast("Changed the rating of 1 file. %s", left);
        else if (left[0]) app_toast("Changed the rating of %d files. %s", done, left);
        else if (J.n == 1) app_toast(stars ? "Rated \"%s\" %s. Ctrl+Z undoes it." : "Removed the rating of \"%s\". Ctrl+Z undoes it.", name, st);
        else if (done == 1) app_toast(stars ? "Rated %d file %s. Ctrl+Z undoes it." : "Removed the rating of %d file. Ctrl+Z undoes it.", done, st);
        else app_toast(stars ? "Rated %d files %s. Ctrl+Z undoes it." : "Removed the rating of %d files. Ctrl+Z undoes it.", done, st);
        return;
    }
    other += cloud;
    if (done && !failed && !other)
        app_toast(done == 1 ? "Changed the %s. Ctrl+Z undoes it." : "Changed the %s of %d files. Ctrl+Z undoes it.", field, done);
    else if (done) app_toast(done == 1 ? "Changed the %s of %d file. %d couldn't be changed."
                                       : "Changed the %s of %d files. %d couldn't be changed.", field, done, failed + other);
    else app_toast(other ? "No selected item has the field \"%s\"." : "Couldn't change the %s. Another app might have the files open.", field);
}

static void mu_run(void *ctx);

static void mu_drop(void *ctx) {   /* the undo list has no place for the record, or it closes */
    if (J.th && !J.undo && J.u == ctx) J.dropped = true;
    else mu_free(ctx);
}

static void mu_push(MetaUndo *u, const char *what) {
    if (u) ui_undo_custom(what, mu_run, mu_drop, u);
}

static void job_push(void) {
    char what[96];
    snprintf(what, sizeof what, J.n == 1 ? "the %s of 1 file" : "the %s of %d files", J.f->name, J.n);
    J.pushed = true;
    mu_push(J.u, what);
}

static void job_end(void) {
    if (!J.undo && !J.pushed) {
        if (J.done) job_push();
        else J.dropped = true;
    }
    job_result();
    job_wait();
    if (Q.open) Q.loaded = false;
}

/* Starts the job. A small job ends in this call, so its message and its Undo are there at once. A longer one goes on
 * while the window stays usable, and Undo stops it. */
static bool job_start(void) {
    J.pushed = J.dropped = false;
    J.cancel = J.finished = J.done = J.failed = J.other = J.cloud = 0;
    J.th = plat_thread_start(meta_job, NULL);
    if (!J.th) { app_toast("Couldn't change the metadata. Try again."); return false; }
    if (plat_thread_join(J.th, 120)) { job_end(); return true; }
    if (!J.undo) job_push();
    return true;
}

static void job_tick(void) {
    if (J.th && plat_atomic_get(&J.finished)) job_end();
}

static bool job_busy(void) {
    job_tick();
    if (J.th) app_toast("A metadata change is still running. Try again when it's done.");
    return J.th != NULL;
}

static void mu_run(void *ctx) {
    MetaUndo *u = (MetaUndo *)ctx;
    if (J.th) {   /* Undo of the job that runs: it stops after the present file */
        bool same = !J.undo && J.u == u;
        plat_atomic_set(&J.cancel, same);
        plat_thread_join(J.th, PLAT_FOREVER);
        if (same) job_wait();
        else job_end();
    }
    if (!u->n) { mu_free(u); app_toast("No file had changed, so there's nothing to undo."); return; }
    if (Q.open) content_free();
    memset(&J, 0, sizeof J);
    J.undo = true;
    J.u = u;
    if (!job_start()) mu_free(u);
}

/* ---- the metadata sheet -------------------------------------------------------------------------------------- */

static void meta_close(void) {
    M.open = false;
    if (Q.open) Q.loaded = false;   /* Quick look reads the file again (and plays the sound again) */
}

static bool meta_open(const wchar_t *path) {
    QkKind kind = quick_meta_kind(path);
    char name[NAME_MAX_U8];
    u8_from_w(name, sizeof name, path_leaf(path), -1);
    if (kind == QK_OTHER) {
        app_toast("You can edit metadata only in JPEG, TIFF, HEIC, MP3, FLAC, M4A and WMA files.");
        return false;
    }
    if (job_busy()) return false;
    if (Q.open) content_free();   /* the sound player keeps the file open */
    memset(&M, 0, sizeof M);
    wcsncpy(M.path, path, ADDR_MAX - 1);
    snprintf(M.name, sizeof M.name, "%s", name);
    M.kind = kind;
    PlatProps *p = plat_props_open(path, true);
    if (!p) { p = plat_props_open(path, false); M.read_only = true; }
    if (!p) {
        app_toast("Couldn't read the metadata of \"%s\".", name);
        if (Q.open) Q.loaded = false;
        return false;
    }
    M.n = quick_fields(kind, M.f, MF);
    if (M.n > MF) M.n = MF;
    for (int i = 0; i < M.n; i++) {
        char raw[256];
        const bool all = plat_props_get(p, M.f[i]->prop, raw, sizeof raw);
        quick_field_show(M.f[i], raw, M.shown[i], sizeof M.shown[i]);
        if (!all) snprintf(M.shown[i], sizeof M.shown[i], "Too long to edit here");   /* never an empty field that replaces it */
        memcpy(M.val[i], M.shown[i], sizeof M.val[i]);
        M.can[i] = all && !M.read_only && plat_props_writable(p, M.f[i]->prop);
    }
    plat_props_close(p);
    M.open = true;
    M.focus = true;
    app.menu = MENU_NONE;
    return true;
}

static void meta_save(void) {
    const char *props[MF], *vals[MF];
    char norm[MF][256];
    int k = 0;
    M.err[0] = 0;
    for (int i = 0; i < M.n; i++) {
        if (!M.can[i] || strcmp(M.val[i], M.shown[i]) == 0) continue;
        const char *why = NULL;
        if (!quick_field_value(M.f[i], M.val[i], norm[k], sizeof norm[k], &why)) {
            snprintf(M.err, sizeof M.err, "%s: %s", M.f[i]->label, why ? why : "");
            bare_focus(BARE_IDI("meta_f", (uint32_t)i));
            return;
        }
        props[k] = M.f[i]->prop;
        vals[k] = norm[k];
        k++;
    }
    if (!k) { meta_close(); return; }
    MetaUndo *u = (MetaUndo *)calloc(1, sizeof *u);
    if (!u || props_write(M.path, props, vals, k, u) != MW_OK) {
        mu_free(u);
        snprintf(M.err, sizeof M.err, "Couldn't save the metadata. Another app might have the file open.");
        return;
    }
    char what[NAME_MAX_U8 + 32];
    snprintf(what, sizeof what, "the metadata of %s", M.name);
    mu_push(u, what);
    app_toast("Saved the metadata of \"%s\". Ctrl+Z undoes it.", M.name);
    meta_close();
}

static void meta_sheet(void) {
    if (bare_key_pressed(BARE_KEY_ESCAPE)) { meta_close(); return; }
    bool first = M.focus;   /* the frame that opened the sheet: its Enter ran the command, so the fields ignore it */
    if (M.focus) {
        M.focus = false;
        for (int i = 0; i < M.n; i++)
            if (M.can[i]) { bare_focus(BARE_IDI("meta_f", (uint32_t)i)); break; }
    }
    bool enter = false;
    bare_stack(.id = BARE_ID("meta_scrim"), .position = BARE_ABSOLUTE, .width = BARE_GROW, .height = BARE_GROW,
               .align = BARE_CENTER, .color = BARE_RGBA(0, 0, 0, L.liquid ? 60 : 110),
               .a11y = { .role = BARE_ROLE_DIALOG, .label = "Edit metadata" }) {
        bare_column(.id = BARE_ID("meta_sheet"), .width = 620, .padding = 22, .gap = 12, .radius = L.liquid ? 26.0f : 8.0f,
                    .glass = L.liquid ? L.glass_menu : (BareGlass){ 0 }, .color = L.liquid ? BARE_CLEAR : L.bar,
                    .border = 1, .border_color = L.edge, .shadow = L.float_shadow, .animate = L.ui) {
            bare_row(.gap = 10, .align = BARE_CENTER) {
                ui_icon(M.kind == QK_AUDIO ? IC_MUSIC : IC_PICTURES, 18, L.accent);
                bare_text(M.kind == QK_AUDIO ? "Edit the tags" : "Edit the photo details", .font = app.font, .size = 17,
                          .weight = BARE_SEMIBOLD, .color = L.text, .shadow = L.text_shadow);
            }
            bare_text(M.name, .font = app.font, .size = L.font, .color = L.muted, .nowrap = true, .ellipsis = true,
                      .shadow = L.text_shadow);
            if (M.read_only)
                bare_text("This file is read-only or open in another app, so you can't change its values.",
                          .font = app.font, .size = L.font, .color = L.text, .shadow = L.text_shadow);
            for (int i = 0; i < M.n; i += 2) {
                bare_row(.width = BARE_GROW, .gap = 12) {
                    for (int j = i; j < i + 2 && j < M.n; j++) {
                        bare_column(.width = BARE_GROW, .gap = 4) {
                            bare_text(M.f[j]->label, .font = app.font, .size = L.font - 1, .color = L.muted, .nowrap = true,
                                      .shadow = L.text_shadow);
                            if (M.can[j]) {
                                BareBox box = { .padding = 8, .radius = L.liquid ? 10.0f : 4.0f, .color = L.field,
                                                .border = 1, .border_color = L.field_border };
                                const char *hint = M.f[j]->type == QK_T_LIST ? "Put ; between words"
                                                 : M.f[j]->type == QK_T_DATE ? "YYYY-MM-DD HH:MM" : "";
                                enter |= bare_input(M.val[j], sizeof M.val[j], .id = BARE_IDI("meta_f", (uint32_t)j),
                                                    .style = &box, .width = BARE_GROW, .caret = L.accent,
                                                    .placeholder = hint, .label = M.f[j]->label).submitted;
                            } else {
                                bare_row(.width = BARE_GROW, .height = 34, .align = BARE_CENTER, .pad = { 0, 8, 0, 8 }) {
                                    bare_text(M.shown[j][0] ? M.shown[j] : "(none)", .font = app.font, .size = L.font,
                                              .color = L.faint, .nowrap = true, .ellipsis = true);
                                }
                            }
                        }
                    }
                    if (i + 1 >= M.n) bare_box(.width = BARE_GROW);
                }
            }
            if (M.err[0])
                bare_text(M.err, .font = app.font, .size = L.font, .color = L.danger, .shadow = L.text_shadow);
            bare_row(.width = BARE_GROW, .gap = 8, .justify = BARE_END) {
                bool any = false;
                for (int i = 0; i < M.n; i++) any |= M.can[i];
                bool cancel = ui_button(BARE_ID("meta_cancel"), 0, "Cancel", true, false).clicked;
                bool go = ui_button(BARE_ID("meta_ok"), 0, "Save", any, true).clicked || (enter && any && !first);
                if (cancel) meta_close();
                else if (go) meta_save();
            }
        }
    }
}

/* :meta FIELD VALUE on the items, with no sheet. */
static bool meta_set(const char *field, const char *value, const wchar_t *const *items, int n) {
    const QkField *f = quick_field_find(field, QK_OTHER);
    if (!f) { app_toast("Enter a field name, such as %s.", "title, artist, album or rating"); return false; }
    char norm[1024];
    const char *why = NULL;
    if (!quick_field_value(f, value, norm, sizeof norm, &why)) { app_toast("%s", why ? why : "That value isn't valid."); return false; }
    if (job_busy()) return false;
    memset(&J, 0, sizeof J);
    J.u = (MetaUndo *)calloc(1, sizeof *J.u);
    J.items = (wchar_t **)calloc((size_t)(n > 0 ? n : 1), sizeof *J.items);
    for (int i = 0; J.items && i < n; i++) {
        J.items[J.n] = w_dup(items[i]);
        if (J.items[J.n]) J.n++;
    }
    J.f = f;
    snprintf(J.value, sizeof J.value, "%s", norm);
    if (Q.open) content_free();
    if (J.u && J.n && job_start()) return true;
    for (int i = 0; i < J.n; i++) free(J.items[i]);
    free(J.items);
    mu_free(J.u);
    memset(&J, 0, sizeof J);
    return false;
}

/* UC_RATE: "0" to "5", or "none". */
static bool rate(const char *stars, const wchar_t *const *items, int n) {
    if (n <= 0) { app_toast("Select a picture or a sound file."); return false; }
    if (!stars) { app_toast("Enter a rating from 0 to 5 stars."); return false; }
    return meta_set("rating", _stricmp(stars, "none") ? stars : "0", items, n);
}

/* ---- the batch image convert --------------------------------------------------------------------------------- */

static void conv_free_items(void) {
    for (int i = 0; i < C.n; i++) free(C.items[i]);
    free(C.items);
    C.items = NULL;
    C.n = 0;
}

typedef struct ConvUndo { wchar_t **paths; OpsId *ids; PlatStat *was; int n; } ConvUndo;

static void cu_free(void *ctx) {
    ConvUndo *u = (ConvUndo *)ctx;
    if (!u) return;
    for (int i = 0; i < u->n; i++) free(u->paths[i]);
    free(u->paths);
    free(u->ids);
    free(u->was);
    free(u);
}

static void cu_queued(void *user, int i, PlatResult hr) { (void)user; (void)i; (void)hr; }
static PlatResult cu_before(void *user, const PlatChar *path) { (void)user; (void)path; return 0; }
static PlatResult cu_after(void *user, const PlatChar *path, PlatResult hr, PlatFileOpMade *made) {
    (void)path; (void)made;
    if (PLAT_FAILED(hr)) (*(int *)user)++;
    return 0;
}
static void cu_progress(void *user, uint32_t total, uint32_t done) { (void)user; (void)total; (void)done; }

/* Undo: the new files go to the Recycle Bin, but only the files that did not change since the convert. */
static void cu_run(void *ctx) {
    ConvUndo *u = (ConvUndo *)ctx;
    if (!ui_seeds_free_or_say((const wchar_t *const *)u->paths, u->n)) { cu_free(u); return; }
    PlatFileOpItem *items = (PlatFileOpItem *)calloc((size_t)u->n, sizeof *items);
    int k = 0, failed = 0, changed = 0;
    for (int i = 0; items && i < u->n; i++) {
        OpsId id;
        PlatStat now;                                   /* a save in place keeps the identity */
        if (!ops_identity(u->paths[i], &id) || id.volume != u->ids[i].volume || id.file != u->ids[i].file ||
            !plat_stat(u->paths[i], &now) || now.size != u->was[i].size || now.written != u->was[i].written) { changed++; continue; }
        items[k++].path = u->paths[i];
    }
    if (k) {
        PlatAtomic cancel = 0;
        PlatFileOpSink sink = { .user = &failed, .cancel = &cancel, .queued = cu_queued, .before = cu_before,
                                .after = cu_after, .progress = cu_progress };
        bool aborted = false;
        plat_fileop_run(PLAT_FILEOP_DELETE, true, false, plat_ui_owner(), items, k, &sink, &aborted);
    }
    free(items);
    Tab *t = active_tab();
    if (t && t->kind == LOC_DIR) tab_reload(t, true);
    if (changed || failed) {
        char moved[96], stayed[96];
        snprintf(moved, sizeof moved, k - failed == 1 ? "Moved %d new picture to the " W_BIN "." : "Moved %d new pictures to the " W_BIN ".",
                 k - failed);
        snprintf(stayed, sizeof stayed, changed + failed == 1 ? "%d stayed because it changed or is in use."
                                                              : "%d stayed because they changed or are in use.", changed + failed);
        app_toast("%s %s", moved, stayed);
    }
    else app_toast(k == 1 ? "Moved the new picture to the " W_BIN "." : "Moved the %d new pictures to the " W_BIN ".", k);
    cu_free(u);
}

static bool path_exists(const wchar_t *path, void *ctx) {
    (void)ctx;
    return plat_attrs(path) != PLAT_ATTR_INVALID;
}

static unsigned conv_main(void *arg) {
    (void)arg;
    bool os = plat_thread_os_begin(PLAT_APARTMENT_MULTI);
    for (int i = 0; i < C.n && !plat_atomic_get(&C.cancel); i++) {
        const wchar_t *src = C.items[i];
        int w = 0, h = 0, ow, oh;
        bool ok = false;
        wchar_t out[ADDR_MAX];
        if (plat_image_size(src, &w, &h)) {
            quick_size_fit(&C.sz, w, h, &ow, &oh);
            QkFormat f = (QkFormat)C.fmt;
            if (f == QK_FMT_KEEP) f = quick_format_of(src);
            if (f == QK_FMT_KEEP) f = QK_FMT_JPEG;   /* WebP, HEIC, AVIF, ...: Windows has no writer for them */
            ok = quick_out_path(src, C.fmt == QK_FMT_KEEP && quick_format_of(src) != QK_FMT_KEEP ? QK_FMT_KEEP : f, path_exists,
                                NULL, out, ADDR_MAX) &&
                 plat_image_write(src, out, (PlatImageFormat)f, ow, oh, C.q);
        }
        plat_lock(&C.lock);
        C.done++;
        if (ok) {
            wchar_t **m = (wchar_t **)realloc(C.made, sizeof *m * (size_t)(C.nmade + 1));
            if (m) { C.made = m; C.made[C.nmade++] = w_dup(out); }
        } else {
            C.failed++;
        }
        plat_unlock(&C.lock);
        app_wake();
    }
    plat_lock(&C.lock);
    C.finished = true;
    plat_unlock(&C.lock);
    app_wake();
    if (os) plat_thread_os_end();
    return 0;
}

static bool conv_check(void) {
    C.err[0] = 0;
    if (!quick_size_parse(C.size, &C.sz)) {
        snprintf(C.err, sizeof C.err, "Enter a size as 50%%, 1920x1080, 800 (the long side), 800x or x600.");
        return false;
    }
    C.q = 0;
    if (C.quality[0]) {
        C.q = atoi(C.quality);
        if (C.q < 1 || C.q > 100) { snprintf(C.err, sizeof C.err, "Enter a JPEG quality from 1 to 100."); return false; }
    }
    if (C.fmt == QK_FMT_KEEP && C.sz.mode == QK_SIZE_NONE) {
        snprintf(C.err, sizeof C.err, "Choose a new format, or enter a new size.");
        return false;
    }
    return true;
}

static void conv_start(void) {
    if (C.running || !conv_check()) return;
    plat_lock_init(&C.lock);
    C.cancel = 0;
    C.done = C.failed = C.nmade = 0;
    C.made = NULL;
    C.finished = false;
    C.th = plat_thread_start(conv_main, NULL);
    if (!C.th) { snprintf(C.err, sizeof C.err, "Couldn't start the conversion."); return; }
    C.running = true;
}

static void conv_finish(void) {
    plat_thread_join(C.th, PLAT_FOREVER);
    plat_thread_free(C.th);
    C.th = NULL;
    C.running = false;
    ConvUndo *u = (ConvUndo *)calloc(1, sizeof *u);
    if (u && C.nmade) {
        u->paths = C.made;
        u->n = C.nmade;
        u->ids = (OpsId *)calloc((size_t)C.nmade, sizeof *u->ids);
        u->was = (PlatStat *)calloc((size_t)C.nmade, sizeof *u->was);
        for (int i = 0; u->ids && u->was && i < u->n; i++) {
            ops_identity(u->paths[i], &u->ids[i]);
            plat_stat(u->paths[i], &u->was[i]);
        }
        C.made = NULL;
        if (u->ids && u->was) ui_undo_custom(u->n == 1 ? "the new picture" : "the new pictures", cu_run, cu_free, u);
        else cu_free(u);
    } else {
        cu_free(u);
        for (int i = 0; i < C.nmade; i++) free(C.made[i]);
        free(C.made);
        C.made = NULL;
    }
    Tab *t = app_tab_by_uid(C.tab);
    if (t && t->kind == LOC_DIR) tab_reload(t, true);
    bool stopped = plat_atomic_get(&C.cancel) != 0;
    if (C.failed) {
        char made[48], bad[64];
        snprintf(made, sizeof made, C.nmade == 1 ? "Made %d new picture." : "Made %d new pictures.", C.nmade);
        snprintf(bad, sizeof bad, C.failed == 1 ? "%d picture couldn't be read or saved." : "%d pictures couldn't be read or saved.", C.failed);
        app_toast("%s %s", made, bad);
    } else if (stopped)
        app_toast(C.nmade == 1 ? "Stopped. Made %d new picture. Ctrl+Z moves it to the " W_BIN "."
                               : "Stopped. Made %d new pictures. Ctrl+Z moves them to the " W_BIN ".", C.nmade);
    else
        app_toast(C.nmade == 1 ? "Made 1 new picture next to the old one. Ctrl+Z moves it to the " W_BIN "."
                               : "Made %d new pictures next to the old ones. Ctrl+Z moves them to the " W_BIN ".", C.nmade);
    conv_free_items();
    C.open = false;
}

static bool conv_open(Tab *t, const wchar_t *const *items, int n, bool resize) {
    if (C.running) { app_toast("A conversion is running. Wait for it to finish."); return false; }
    conv_free_items();
    memset(&C, 0, sizeof C);
    C.items = (wchar_t **)calloc((size_t)(n > 0 ? n : 1), sizeof *C.items);
    for (int i = 0; C.items && i < n; i++) {
        if (quick_is_image(items[i]) && !(plat_attrs(items[i]) & FS_ATTR_DIR)) C.items[C.n++] = w_dup(items[i]);
        else C.skipped++;
    }
    if (!C.n) {
        conv_free_items();
        app_toast("Select one or more pictures (JPEG, PNG, GIF, BMP, TIFF, WebP, HEIC).");
        return false;
    }
    C.tab = t ? t->uid : 0;
    C.resize = resize;
    C.fmt = resize ? QK_FMT_KEEP : QK_FMT_JPEG;
    snprintf(C.quality, sizeof C.quality, "90");
    C.open = true;
    C.focus = true;
    app.menu = MENU_NONE;
    return true;
}

static void conv_sheet(void) {
    if (C.running) {
        plat_lock(&C.lock);
        bool fin = C.finished;
        plat_unlock(&C.lock);
        if (fin) { conv_finish(); return; }
    }
    if (bare_key_pressed(BARE_KEY_ESCAPE)) {
        if (C.running) plat_atomic_set(&C.cancel, 1);
        else { conv_free_items(); C.open = false; return; }
    }
    bool first = C.focus;   /* the frame that opened the sheet: its Enter ran the command, so the fields ignore it */
    if (C.focus) { C.focus = false; bare_focus(BARE_ID("conv_size")); }
    bool enter = false;
    bare_stack(.id = BARE_ID("conv_scrim"), .position = BARE_ABSOLUTE, .width = BARE_GROW, .height = BARE_GROW,
               .align = BARE_CENTER, .color = BARE_RGBA(0, 0, 0, L.liquid ? 60 : 110),
               .a11y = { .role = BARE_ROLE_DIALOG, .label = "Convert pictures" }) {
        bare_column(.id = BARE_ID("conv_sheet"), .width = 560, .padding = 22, .gap = 12, .radius = L.liquid ? 26.0f : 8.0f,
                    .glass = L.liquid ? L.glass_menu : (BareGlass){ 0 }, .color = L.liquid ? BARE_CLEAR : L.bar,
                    .border = 1, .border_color = L.edge, .shadow = L.float_shadow, .animate = L.ui) {
            char title[96], sub[200];
            snprintf(title, sizeof title, C.n == 1 ? "%s 1 picture" : "%s %d pictures", C.resize ? "Resize" : "Convert", C.n);
            snprintf(sub, sizeof sub, "The new files go next to the old files. The old files don't change.%s",
                     C.skipped ? " Items that aren't pictures are left out." : "");
            bare_row(.gap = 10, .align = BARE_CENTER) {
                ui_icon(IC_PICTURES, 18, L.accent);
                bare_text(title, .font = app.font, .size = 17, .weight = BARE_SEMIBOLD, .color = L.text, .shadow = L.text_shadow);
            }
            bare_text(sub, .font = app.font, .size = L.font, .color = L.muted, .shadow = L.text_shadow);
            bare_text("Format", .font = app.font, .size = L.font - 1, .color = L.muted, .shadow = L.text_shadow);
            bare_row(.width = BARE_GROW, .gap = 6) {
                static const char *const labels[] = { "Keep", "JPEG", "PNG", "BMP", "TIFF", "GIF" };
                for (int f = 0; f < 6; f++)
                    if (ui_button(BARE_IDI("conv_fmt", (uint32_t)f), C.fmt == f ? IC_CHECK : 0, labels[f], !C.running,
                                  C.fmt == f).clicked)
                        C.fmt = f;
            }
            bare_row(.width = BARE_GROW, .gap = 10) {
                BareBox box = { .padding = 8, .radius = L.liquid ? 10.0f : 4.0f, .color = L.field, .border = 1,
                                .border_color = L.field_border };
                bare_column(.width = BARE_GROW, .gap = 4) {
                    bare_text("Size, such as 50%, 1920x1080, 800 or x600 (empty to keep)", .font = app.font, .size = L.font - 1,
                              .color = L.muted, .nowrap = true, .shadow = L.text_shadow);
                    enter |= bare_input(C.size, sizeof C.size, .id = BARE_ID("conv_size"), .style = &box, .width = BARE_GROW,
                                        .caret = L.accent, .placeholder = "Keep the size", .label = "Size").submitted;
                }
                bare_column(.width = 120, .gap = 4) {
                    bare_text("JPEG quality", .font = app.font, .size = L.font - 1, .color = L.muted, .nowrap = true,
                              .shadow = L.text_shadow);
                    enter |= bare_input(C.quality, sizeof C.quality, .id = BARE_ID("conv_q"), .style = &box, .width = BARE_GROW,
                                        .caret = L.accent, .placeholder = "90", .label = "JPEG quality").submitted;
                }
            }
            if (C.err[0]) bare_text(C.err, .font = app.font, .size = L.font, .color = L.danger, .shadow = L.text_shadow);
            if (C.running) {
                plat_lock(&C.lock);
                int done = C.done;
                plat_unlock(&C.lock);
                char prog[64];
                snprintf(prog, sizeof prog, "%d of %d done", done, C.n);
                bare_text(prog, .font = app.font, .size = L.font, .color = L.text, .shadow = L.text_shadow);
                bare_stack(.width = BARE_GROW, .height = 4, .radius = 2, .color = L.track) {
                    bare_row(.width = BARE_GROW, .height = 4) {
                        bare_box(.width = BARE_PERCENT(100.0f * (float)done / (float)C.n), .height = 4, .radius = 2,
                                 .color = L.accent);
                    }
                }
            }
            bare_row(.width = BARE_GROW, .gap = 8, .justify = BARE_END) {
                if (C.running) {
                    if (ui_button(BARE_ID("conv_stop"), 0, "Stop", !plat_atomic_get(&C.cancel), false).clicked)
                        plat_atomic_set(&C.cancel, 1);
                } else {
                    bool cancel = ui_button(BARE_ID("conv_cancel"), 0, "Cancel", true, false).clicked;
                    bool go = ui_button(BARE_ID("conv_ok"), 0, C.resize ? "Resize" : "Convert", true, true).clicked || (enter && !first);
                    if (cancel) { conv_free_items(); C.open = false; }
                    else if (go) conv_start();
                }
            }
        }
    }
}

/* ---- the frame, the keys and the commands ---------------------------------------------------------------------- */

void ui_quick_sheet(void) {
    job_tick();
    if (Q.open) quick_sheet();
    else if (Q.loaded || Q.handler_on) content_free();
    if (M.open) meta_sheet();
    if (C.open) conv_sheet();
}

bool ui_quick_keys(void) {
    if (!Q.open || M.open || C.open || others_open()) return false;
    if (plat_qprev_escape()) { quick_close(); return true; }
    bool ctrl = bare_key_down(BARE_KEY_CTRL), alt = bare_key_down(BARE_KEY_ALT);
    if (ctrl || alt) return true;   /* no folder keys while Quick look shows */
    BareId f = bare_focused();
    if (f && (bare_key_pressed(BARE_KEY_SPACE) || bare_key_pressed(BARE_KEY_ENTER))) return true;   /* a button of the sheet */
    if (bare_key_pressed(BARE_KEY_ESCAPE) || bare_key_pressed(BARE_KEY_SPACE)) { quick_close(); return true; }
    if (bare_key_pressed(BARE_KEY_LEFT) || bare_key_pressed(BARE_KEY_UP)) quick_move(-1, false);
    else if (bare_key_pressed(BARE_KEY_RIGHT) || bare_key_pressed(BARE_KEY_DOWN)) quick_move(1, false);
    else if (bare_key_pressed(BARE_KEY_HOME)) quick_move(-1, true);
    else if (bare_key_pressed(BARE_KEY_END)) quick_move(1, true);
    else if (bare_key_pressed(BARE_KEY_ENTER) && !Q.waiting) {
        const wchar_t *one[1] = { Q.item };
        Tab *t = Q.tab ? app_tab_by_uid(Q.tab) : active_tab();
        quick_close();
        ui_cmd_on(UC_OPEN, t, one, 1);
    }
    return true;
}

void ui_quick_quit(void) {
    if (J.th) {   /* a rating of many files stops after the present file */
        plat_atomic_set(&J.cancel, 1);
        job_wait();
    }
    if (C.running) {
        plat_atomic_set(&C.cancel, 1);
        plat_thread_join(C.th, PLAT_FOREVER);
        plat_thread_free(C.th);
        C.th = NULL;
        C.running = false;
        for (int i = 0; i < C.nmade; i++) free(C.made[i]);
        free(C.made);
        C.made = NULL;
    }
    conv_free_items();
    content_free();
    Q.open = false;
}

static bool look_run(Tab *t, const wchar_t *const *items, int n) {
    if (Q.open) { quick_close(); return true; }   /* :look again closes it */
    const FsEntry *e = NULL;
    if (t && tab_lists(t)) {
        if (n > 0) {   /* an item of the menu or a typed path: its row, when the tab shows it */
            wchar_t p[ADDR_MAX];
            for (int i = 0; i < tab_count(t) && !e; i++) {
                const FsEntry *x = tab_at(t, i);
                tab_entry_path(t, x, p, ADDR_MAX);
                if (plat_path_cmp(p, items[0]) == 0) e = x;
            }
        } else {
            int p = t->focus ? tab_find(t, t->focus) : -1;
            if (p < 0) for (int i = 0; i < tab_count(t) && p < 0; i++) if (tab_selected(t, tab_at(t, i)->id)) p = i;
            if (p >= 0) e = tab_at(t, p);
        }
    }
    if (!e && n <= 0) { app_toast("Select an item to look at."); return false; }
    if (e) {
        if (!tab_selected(t, e->id)) { tab_select_none(t); tab_select(t, e->id, true); }
        t->focus = e->id;
    }
    quick_show(e ? t : NULL, e, e ? NULL : items[0]);
    return true;
}

bool ui_quick_run(int id, Tab *t, const char *const *argv, int argc, const wchar_t *const *items, int n) {
    switch (id) {
    case UC_QUICK:
        return look_run(t, items, n);
    case UC_META:
        if (n <= 0) { app_toast("Select a picture or a sound file."); return false; }
        if (argc == 0) return meta_open(items[0]);
        {
            char value[1100] = "";   /* longer than a value can be: quick_field_value refuses a cut one */
            int k = 0;
            for (int i = 1; i < argc && k < (int)sizeof value; i++)
                k += snprintf(value + k, sizeof value - (size_t)k, "%s%s", i > 1 ? " " : "", argv[i]);
            return meta_set(argv[0], value, items, n);
        }
    case UC_RATE:
        return rate(argc > 0 ? argv[0] : NULL, items, n);
    case UC_IMAGE_CONVERT: case UC_IMAGE_RESIZE: {
        bool resize = id == UC_IMAGE_RESIZE;
        if (!conv_open(t, items, n, resize)) return false;
        if (argc == 0) return true;   /* the sheet asks */
        if (resize) {
            snprintf(C.size, sizeof C.size, "%s", argv[0]);
            if (argc > 1) snprintf(C.quality, sizeof C.quality, "%s", argv[1]);
        } else {
            C.fmt = quick_format_parse(argv[0]);
            if (C.fmt == QK_FMT_KEEP && _stricmp(argv[0], "keep") != 0) {
                app_toast("Enter a format: jpg, png, bmp, tiff or gif.");
                conv_free_items();
                C.open = false;
                return false;
            }
            if (argc > 1) snprintf(C.size, sizeof C.size, "%s", argv[1]);
            if (argc > 2) snprintf(C.quality, sizeof C.quality, "%s", argv[2]);
        }
        conv_start();   /* the sheet shows the progress, or what is not correct */
        return true;
    }
    default:
        return false;
    }
}
