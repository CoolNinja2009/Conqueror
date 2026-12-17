/* ui_bigtext.c: the large-file view of the editor (docs/plans/m10-safe-saving.md, section 2.7).
 *
 * The view shows a file that is larger than 16 MB, or that has a line longer than 32 KB, as read-only text. The text
 * is never in a BareDoc. The reader (src/ed/edbig.c) has one worker thread for each view: it finds the encoding,
 * makes a sparse line index, and reads the lines on the screen. The view never waits for it: a line that is not
 * read yet shows "…", and the wake of the worker draws it later. Lines that the index does not reach yet are not
 * known, so the scroll range grows while the index is made.
 *
 * The rows are virtual: the view keeps the number of the first line on the screen (a 64-bit number), and draws
 * only the rows that fit. Its own scroll bar maps the whole file, so the positions stay exact in a file with many
 * millions of lines.
 *
 * Keys in the list of lines: Up, Down, Page Up and Page Down move the focus line. Home and End go to the first and
 * the last line. Left and Right move the text sideways. Ctrl+C copies the focus line (at most 1 MB).
 *
 * The preview pane draws the same view with ui_big_draw_preview: the lines and the scroll bar only. There, the list
 * does not take the keyboard focus. "Open in editor" moves the same view into the workspace. */
#include "app.h"
#include "ed/edbig.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define BIG_ROW_H   20.0f
#define BIG_FONT    13.0f
#define BIG_CHAR_W  (BIG_FONT * 0.6f)    /* the width of a character of the editor font, about */
#define BIG_SIDE    8                    /* characters for each Left or Right */
#define BIG_BAR_W   12.0f
#define BIG_THUMB_MIN 28.0f
#define NO_LINE     (-1)

struct UiBig {
    EdBig *b;
    uint32_t uid;                   /* the document: it makes the ids of the view */
    int64_t top;                    /* the first line on the screen */
    int64_t focus;                  /* the focus line (NO_LINE: none) */
    int64_t pending;                /* a line to show when the index reaches it (NO_LINE: none) */
    int left;                       /* characters of each line that are moved out at the left */
    float view_h, view_w;           /* the list in the last frame */
    float wheel;                    /* wheel pixels that did not make a whole line yet */
    bool dragging;
    float grab;                     /* where the thumb was held, from its top */
    char go[32];
    char query[256];
    bool match_case;
    uint32_t find_seq;              /* the find of this view (0: none) */
    EdBigFind find_seen;
    bool copy_wait;
    char note[200];                 /* a message under the tools ("": none) */
    double opened_at;               /* bare_time() when the document opened */
    char last_query[256];           /* the text and the case of the last search, for Next */
    bool last_case;
    bool first_told, done_told;
};

static void wake(void *user) { (void)user; bare_wake(); }

UiBig *ui_big_open(const wchar_t *path, uint32_t uid, double opened_at) {
    wchar_t api[ADDR_MAX];
    path_for_api(api, ADDR_MAX, path);
    UiBig *v = calloc(1, sizeof *v);
    if (!v) return NULL;
    v->b = edbig_open(api, wake, NULL);
    if (!v->b) { free(v); return NULL; }
    v->uid = uid;
    v->focus = v->pending = NO_LINE;
    v->view_h = 400;
    v->view_w = 800;
    v->opened_at = opened_at;
    return v;
}

void ui_big_free(UiBig *v) {
    if (!v) return;
    EdBigInfo in;
    edbig_info(v->b, &in);
    uint64_t t0 = plat_perf_counter();
    edbig_close(v->b);   /* it cancels the worker and joins it */
    if (getenv("CONQUEROR_FRAMETIMES"))   /* for the measures (main.c) */
        fprintf(stderr, "conqueror: large view: closed at %.1f %% of the index in %.2f ms\n",
                in.size ? 100.0 * (double)in.scanned / (double)in.size : 100.0,
                (double)(plat_perf_counter() - t0) * 1000.0 / (double)plat_perf_frequency());
    free(v);
}

bool ui_big_info(UiBig *v, struct EdBigInfo *out) {
    if (!v) return false;
    edbig_info(v->b, out);
    return true;
}

bool ui_big_binary(UiBig *v) {
    EdBigInfo in;
    return v && ui_big_info(v, &in) && in.binary;
}

static BareId list_id(const UiBig *v) { return BARE_IDI("big_list", v->uid); }

/* A number with a comma after each three digits: "5,000,000". */
static void commas(char *out, int cap, uint64_t n) {
    char d[32];
    int k = snprintf(d, sizeof d, "%llu", (unsigned long long)n), o = 0;
    for (int i = 0; i < k && o < cap - 2; i++) {
        if (i && (k - i) % 3 == 0) out[o++] = ',';
        out[o++] = d[i];
    }
    out[o] = 0;
}

static int full_rows(const UiBig *v) {
    int n = (int)(v->view_h / BIG_ROW_H);
    return n < 1 ? 1 : n;
}

/* The line comes to the middle of the screen and gets the focus. */
static void place(UiBig *v, int64_t line) {
    v->focus = line;
    int64_t t = line - full_rows(v) / 2;
    v->top = t < 0 ? 0 : t;
}

/* Shows a line (from 0), now or when the index reaches it. */
static void show_line(UiBig *v, uint64_t line, const EdBigInfo *in) {
    if (line < in->lines) {
        place(v, (int64_t)line);
        v->pending = NO_LINE;
    } else if (in->done) {
        place(v, in->lines ? (int64_t)in->lines - 1 : 0);
        v->pending = NO_LINE;
    } else {
        char n[32];
        commas(n, sizeof n, line + 1);
        v->pending = (int64_t)line;
        snprintf(v->note, sizeof v->note, "Line %s shows when the editor has read it.", n);
    }
}

void ui_big_go(UiBig *v, uint64_t line) {
    if (!v) return;
    EdBigInfo in;
    edbig_info(v->b, &in);
    v->note[0] = 0;
    show_line(v, line, &in);
    bare_focus(list_id(v));
}

void ui_big_focus(UiBig *v, int what) {
    if (!v) return;
    bare_focus(what == UI_BIG_FIND ? BARE_IDI("big_find", v->uid) : what == UI_BIG_GOTO ? BARE_IDI("big_go", v->uid)
                                                                                      : list_id(v));
}

/* "1,234,567" or "1234567": a line number from 1. False when it is not a number. */
static bool parse_line(const char *s, uint64_t *out) {
    uint64_t v = 0;
    int digits = 0;
    for (; *s; s++) {
        if (*s == ' ' || *s == ',' || *s == '.' || *s == '_') continue;
        if (*s < '0' || *s > '9' || v > UINT64_MAX / 10 - 10) return false;
        v = v * 10 + (uint64_t)(*s - '0');
        digits++;
    }
    if (!digits || v == 0) return false;
    *out = v;
    return true;
}

/* The text of a row: the characters from v->left, tabs as spaces to the next multiple of 4, other control
 * characters as spaces, at most cols characters, and "…" when the line continues. */
static void row_text(const UiBig *v, const char *s, int n, uint64_t full, int cols, char *out, int cap) {
    int o = 0, col = 0, i = 0;
    while (i < n && col < v->left) {   /* the characters at the left */
        unsigned char c = (unsigned char)s[i];
        int k = c < 0x80 ? 1 : c >= 0xF0 ? 4 : c >= 0xE0 ? 3 : c >= 0xC0 ? 2 : 1;
        col += c == '\t' ? 4 - col % 4 : 1;
        i += k;
    }
    int shown = 0;
    while (i < n && shown < cols && o < cap - 8) {
        unsigned char c = (unsigned char)s[i];
        if (c == '\t') {
            int k = 4 - (col + shown) % 4;
            while (k-- > 0 && shown < cols && o < cap - 8) { out[o++] = ' '; shown++; }
            i++;
            continue;
        }
        if (c < 0x20 || c == 0x7F) { out[o++] = ' '; shown++; i++; continue; }
        int k = c < 0x80 ? 1 : c >= 0xF0 ? 4 : c >= 0xE0 ? 3 : c >= 0xC0 ? 2 : 1;
        if (i + k > n || o + k > cap - 8) break;
        memcpy(out + o, s + i, (size_t)k);
        o += k;
        i += k;
        shown++;
    }
    if (i < n || full > (uint64_t)n) { memcpy(out + o, "\xE2\x80\xA6", 3); o += 3; }   /* "…" */
    out[o] = 0;
}

/* Moves the focus line by delta lines, and the screen with it. */
static void move_focus(UiBig *v, int64_t delta, uint64_t known) {
    if (!known) return;
    int64_t f = v->focus == NO_LINE ? v->top : v->focus + delta;
    if (f < 0) f = 0;
    if (f > (int64_t)known - 1) f = (int64_t)known - 1;
    v->focus = f;
    int rows = full_rows(v);
    if (f < v->top) v->top = f;
    else if (f >= v->top + rows) v->top = f - rows + 1;
}

/* The answer of the reader to a find or a copy. */
static void results(UiBig *v, const EdBigInfo *in) {
    if (v->find_seq && in->find_seq == v->find_seq && in->find != v->find_seen) {
        v->find_seen = in->find;
        char n[32];
        if (in->find == ED_BIG_FIND_FOUND) {
            v->note[0] = 0;
            show_line(v, in->find_line, in);
            commas(n, sizeof n, in->find_line + 1);
            char said[64];
            snprintf(said, sizeof said, "Line %s", n);
            bare_announce(said, false);
        } else if (in->find == ED_BIG_FIND_NOT_FOUND) {
            commas(n, sizeof n, in->find_from);
            if (in->find_from) snprintf(v->note, sizeof v->note, "Not found after line %s.", n);
            else snprintf(v->note, sizeof v->note, "Not found.");
            bare_announce(v->note, false);
        } else if (in->find == ED_BIG_FIND_FAILED) {
            snprintf(v->note, sizeof v->note, "The file could not be read.");
        } else if (in->find == ED_BIG_FIND_STOPPED) {
            v->note[0] = 0;
        }
    }
    if (v->copy_wait) {
        size_t len = 0;
        uint64_t line = 0;
        bool cut = false, failed = false;
        char *t = edbig_take_copy(v->b, &len, &line, &cut, &failed);
        if (t || failed) {
            v->copy_wait = false;
            char n[32];
            commas(n, sizeof n, line + 1);
            if (t) {
                bare_set_clipboard(t);
                if (cut) app_toast("Copied the first 1 MB of line %s.", n);
                else app_toast("Copied line %s.", n);
            } else {
                app_toast("Line %s could not be read.", n);
            }
            free(t);
        }
    }
}

/* The scroll bar: the whole file. A drag of the thumb (or a press on the track) moves the screen. */
static void scroll_bar(UiBig *v, uint64_t known, int rows) {
    int64_t max_top = (int64_t)known > rows ? (int64_t)known - rows : 0;
    BareColor track = L.dark ? BARE_RGBA(255, 255, 255, 14) : BARE_RGBA(0, 0, 0, 12);
    BareColor thumb = L.dark ? BARE_RGBA(255, 255, 255, 90) : BARE_RGBA(0, 0, 0, 80);
    if (app.high_contrast) track = BARE_CLEAR, thumb = L.text;
    bare_stack(.id = BARE_IDI("big_bar", v->uid), .width = BIG_BAR_W, .height = BARE_GROW, .radius = BIG_BAR_W / 2,
               .color = track, .border = app.high_contrast ? 1.0f : 0.0f, .border_color = L.text) {
        BareState s = bare_this();
        float h = s.rect.h > 0 ? s.rect.h : v->view_h;
        float th = max_top ? h * (float)rows / (float)known : h;
        if (th < BIG_THUMB_MIN) th = BIG_THUMB_MIN;
        if (th > h) th = h;
        float room = h - th;
        float ty = max_top && room > 0 ? room * (float)((double)v->top / (double)max_top) : 0;
        if (s.pressed && max_top) {
            float my = bare_mouse().y - s.rect.y;
            if (!v->dragging) {
                v->dragging = true;
                v->grab = my >= ty && my <= ty + th ? my - ty : th / 2;
            }
            float y = my - v->grab;
            double f = room > 0 ? (double)y / (double)room : 0;
            if (f < 0) f = 0;
            if (f > 1) f = 1;
            v->top = (int64_t)(f * (double)max_top + 0.5);
            ty = room * (float)f;
        } else if (!s.pressed) {
            v->dragging = false;
        }
        if (s.hovered) {
            BareVec2 w = bare_wheel();
            v->wheel += w.y;
        }
        if (max_top)   /* no thumb when all lines fit */
            bare_box(.position = BARE_ABSOLUTE, .x = 2, .y = ty, .width = BIG_BAR_W - 4, .height = th,
                     .radius = (BIG_BAR_W - 4) / 2, .color = thumb, .passthrough = true);
    }
}

/* The view. preview: the list of lines and the scroll bar only (the preview pane): no tools row, no note, and the
 * list does not take the keyboard focus, so the file list keeps the arrow keys. */
static bool draw_view(UiBig *v, bool preview) {
    EdBigInfo in;
    edbig_info(v->b, &in);
    uint64_t known = in.ready ? in.lines : 0;
    results(v, &in);
    if (v->pending != NO_LINE) {
        if ((uint64_t)v->pending < known) {
            place(v, v->pending);
            v->pending = NO_LINE;
            v->note[0] = 0;
        } else if (in.done) {
            place(v, known ? (int64_t)known - 1 : 0);
            v->pending = NO_LINE;
            v->note[0] = 0;
        }
    }
    int rows = full_rows(v);
    int64_t max_top = (int64_t)known > rows ? (int64_t)known - rows : 0;
    if (v->top > max_top) v->top = max_top;
    if (v->top < 0) v->top = 0;
    edbig_want(v->b, (uint64_t)v->top, rows + 1);

    bool hex = false;
    bool running = in.find == ED_BIG_FIND_RUNNING && in.find_seq == v->find_seq && v->find_seq;
    char note[200];
    snprintf(note, sizeof note, "%s", v->note);
    if (running) {
        uint64_t span = in.size > in.find_start ? in.size - in.find_start : 1;
        uint64_t done = in.find_pos > in.find_start ? in.find_pos - in.find_start : 0;
        snprintf(note, sizeof note, "Search: %d %%", (int)(done * 100 / span));
    }
    bare_column(.id = BARE_IDI("big_view", v->uid), .width = BARE_GROW, .height = BARE_GROW, .gap = 6,
                .a11y = { .role = BARE_ROLE_GROUP, .label = "Large file" }) {
        if (!preview) bare_row(.id = BARE_IDI("big_tools", v->uid), .width = BARE_GROW, .height = 40, .gap = 6, .align = BARE_CENTER,
                 .a11y = { .role = BARE_ROLE_TOOLBAR, .label = "Large file tools" }) {
            BareBox box = { .padding = 7, .radius = L.liquid ? 10.0f : 4.0f, .color = L.field, .border = 1,
                            .border_color = L.field_border, .focus = { .border_color = L.accent } };
            BareState f = bare_input(v->go, sizeof v->go, .id = BARE_IDI("big_go", v->uid), .style = &box, .width = 130,
                                     .caret = L.accent, .placeholder = "Go to line", .label = "Go to line");
            bool go = f.submitted && v->go[0];
            go |= ui_button(BARE_IDI("big_go_b", v->uid), 0, "Go", v->go[0] != 0 && known > 0, false).clicked;
            if (go) {
                uint64_t line;
                if (parse_line(v->go, &line)) {
                    v->note[0] = 0;
                    show_line(v, line - 1, &in);
                } else {
                    snprintf(v->note, sizeof v->note, "Type a line number, for example 5000000.");
                }
            }
            bare_box(.width = 1, .height = 22, .color = L.hairline);
            f = bare_input(v->query, sizeof v->query, .id = BARE_IDI("big_find", v->uid), .style = &box, .width = 220,
                           .caret = L.accent, .placeholder = "Find", .label = "Find");
            bool next = f.submitted && v->query[0];
            if (ui_button(BARE_IDI("big_case", v->uid), v->match_case ? IC_CHECK : 0, "Match case", true, false).clicked)
                v->match_case = !v->match_case;
            next |= ui_button(BARE_IDI("big_next", v->uid), 0, "Next", v->query[0] != 0 && known > 0, false).clicked;
            if (ui_button(BARE_IDI("big_stop", v->uid), 0, "Stop", running, false).clicked) edbig_find_stop(v->b);
            if (next && known > 0) {
                /* a new text starts at the focused line; the same text again starts after it */
                bool again = v->match_case == v->last_case && !strcmp(v->query, v->last_query);
                snprintf(v->last_query, sizeof v->last_query, "%s", v->query);
                v->last_case = v->match_case;
                uint64_t from = v->focus != NO_LINE ? (uint64_t)v->focus + (again ? 1 : 0) : (uint64_t)v->top;
                v->note[0] = 0;
                v->find_seq = edbig_find(v->b, v->query, v->match_case, from);
                v->find_seen = ED_BIG_FIND_RUNNING;
                if (!v->find_seq) snprintf(v->note, sizeof v->note, "Type one line of text to find.");
            }
            bare_box(.width = BARE_GROW);
            if (ui_button(BARE_IDI("big_hex", v->uid), 0, "Show in hex view", true, false).clicked) hex = true;
        }
        if (note[0] && !preview) bare_text(note, .font = app.font, .size = 12, .color = L.text, .shadow = L.text_shadow);
        BareColor back = L.liquid && !app.high_contrast ? (L.dark ? BARE_RGB(26, 28, 38) : BARE_RGB(250, 250, 252))
                                                        : L.field;
        bare_row(.width = BARE_GROW, .height = BARE_GROW, .gap = 4) {
            bare_column(.id = list_id(v), .width = BARE_GROW, .height = BARE_GROW, .clip = true, .focusable = !preview,
                        .radius = L.liquid ? 10.0f : 2.0f, .color = back, .border = 1, .border_color = L.field_border,
                        .focus = { .border_color = L.accent }, .pad = { 4, 0, 4, 0 },
                        .a11y = { .role = BARE_ROLE_LIST, .label = "Lines" }) {
                BareState ls = bare_this();
                if (ls.rect.h > 8) v->view_h = ls.rect.h - 8;
                if (ls.rect.w > 0) v->view_w = ls.rect.w;
                if (ls.hovered) v->wheel += bare_wheel().y;
                if (ls.hovered && bare_wheel().x != 0) {   /* Shift and the wheel: sideways */
                    v->left += bare_wheel().x > 0 ? BIG_SIDE : -BIG_SIDE;
                    if (v->left < 0) v->left = 0;
                }
                if (ls.focused && !preview) {
                    bool ctrl = bare_key_down(BARE_KEY_CTRL);
                    if (bare_key_pressed(BARE_KEY_DOWN)) move_focus(v, 1, known);
                    else if (bare_key_pressed(BARE_KEY_UP)) move_focus(v, -1, known);
                    else if (bare_key_pressed(BARE_KEY_PAGE_DOWN)) move_focus(v, rows - 1, known);
                    else if (bare_key_pressed(BARE_KEY_PAGE_UP)) move_focus(v, -(rows - 1), known);
                    else if (bare_key_pressed(BARE_KEY_HOME)) move_focus(v, -(int64_t)known, known);
                    else if (bare_key_pressed(BARE_KEY_END)) move_focus(v, (int64_t)known, known);
                    else if (bare_key_pressed(BARE_KEY_RIGHT)) v->left += BIG_SIDE;
                    else if (bare_key_pressed(BARE_KEY_LEFT)) v->left = v->left > BIG_SIDE ? v->left - BIG_SIDE : 0;
                    else if (ctrl && bare_key_pressed(BARE_KEY_C) && v->focus != NO_LINE) {
                        edbig_copy(v->b, (uint64_t)v->focus);
                        v->copy_wait = true;
                    }
                    if (v->left > ED_BIG_TEXT) v->left = ED_BIG_TEXT;
                }
                if (in.failed && !in.ready) {
                    bare_row(.width = BARE_GROW, .height = BIG_ROW_H, .pad = { 0, 8, 0, 8 }, .align = BARE_CENTER) {
                        bare_text("The file could not be read.", .font = app.font, .size = 12, .color = L.text);
                    }
                }
                char digits[32];
                int dn = snprintf(digits, sizeof digits, "%llu", (unsigned long long)(known ? known : 1));
                float num_w = (float)dn * BIG_CHAR_W;
                int cols = (int)((v->view_w - num_w - 40) / BIG_CHAR_W) + 2;
                if (cols < 16) cols = 16;
                if (cols > ED_BIG_TEXT) cols = ED_BIG_TEXT;
                static char text[ED_BIG_TEXT + 1], shown[ED_BIG_TEXT * 2 + 16];
                bool all = known > 0;
                for (int i = 0; i <= rows && known; i++) {
                    uint64_t line = (uint64_t)v->top + (uint64_t)i;
                    if (line >= known) break;
                    uint64_t full = 0;
                    int r = edbig_line(v->b, line, text, sizeof text, &full);
                    if (r >= 0) row_text(v, text, r, full, cols, shown, sizeof shown);
                    else if (r == ED_BIG_FAILED) snprintf(shown, sizeof shown, "The line could not be read.");
                    else snprintf(shown, sizeof shown, "\xE2\x80\xA6");
                    if (r == ED_BIG_WAIT && i < rows) all = false;
                    char num[32];
                    snprintf(num, sizeof num, "%*llu", dn, (unsigned long long)(line + 1));
                    bool on = (int64_t)line == v->focus;
                    bare_row(.id = BARE_IDI("big_row", (uint32_t)i), .width = BARE_GROW, .height = BIG_ROW_H,
                             .pad = { 0, 8, 0, 8 }, .gap = 14, .align = BARE_CENTER,
                             .color = on ? L.accent_soft : BARE_CLEAR,
                             .a11y = { .role = BARE_ROLE_LIST_ITEM, .label = shown, .selected = on,
                                       .index = line < 0x7FFFFFFF ? (int)line + 1 : 0x7FFFFFFF,
                                       .count = known < 0x7FFFFFFF ? (int)known : 0x7FFFFFFF }) {
                        if (bare_this().clicked) {
                            v->focus = (int64_t)line;
                            if (!preview) bare_focus(list_id(v));
                        }
                        bare_text(num, .font = BARE_MONO, .size = BIG_FONT, .color = L.muted, .nowrap = true);
                        bare_text(shown, .font = BARE_MONO, .size = BIG_FONT, .color = r >= 0 ? L.text : L.muted,
                                  .nowrap = true);
                    }
                }
                /* For the measures with CONQUEROR_FRAMETIMES (main.c): the time to the first rows, and to the end of
                 * the index. */
                if (all && !v->first_told) {
                    v->first_told = true;
                    if (getenv("CONQUEROR_FRAMETIMES"))
                        fprintf(stderr, "conqueror: large view: the first rows after %.1f ms\n",
                                (bare_time() - v->opened_at) * 1000.0);
                }
                if (in.done && !v->done_told) {
                    v->done_told = true;
                    if (getenv("CONQUEROR_FRAMETIMES"))
                        fprintf(stderr, "conqueror: large view: the index of %llu lines after %.1f ms\n",
                                (unsigned long long)in.lines, (bare_time() - v->opened_at) * 1000.0);
                }
            }
            scroll_bar(v, known, rows);
        }
    }
    /* the wheel: three lines for each notch (100 pixels) */
    int64_t lines = (int64_t)(v->wheel * 3.0f / 100.0f);
    if (lines) {
        v->wheel -= (float)lines * 100.0f / 3.0f;
        v->top += lines;
        if (v->top > max_top) v->top = max_top;
        if (v->top < 0) v->top = 0;
    }
    edbig_want(v->b, (uint64_t)v->top, rows + 1);   /* the wheel or the scroll bar moved the screen */
    return hex;
}

bool ui_big_draw(UiBig *v) { return draw_view(v, false); }

void ui_big_draw_preview(UiBig *v) { draw_view(v, true); }
