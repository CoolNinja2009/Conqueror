/* ui_hex.c: the hex view of the editor (docs/plans/m10-code-editor.md, section 2.7).
 *
 * The view is read-only. It shows a window of 4 MB of the file (262,144 rows of 16 bytes), so that the scroll
 * positions stay exact also in a very large file. "Previous" and "Next" move the window, and the offset field
 * moves to one byte. Only the rows on the screen are declared (bare_visible). The reader (src/ed/edhex.c) reads
 * 64 KB blocks when they are necessary. It opens the file for each block and closes it again, so the view keeps
 * no handle open.
 *
 * Keys in the list of rows: Up, Down, Page Up and Page Down scroll. Home and End go to the first and the last
 * byte of the file. Escape leaves the hex view (ui_hex_draw returns true). */
#include "app.h"
#include "ed/edhex.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define HEX_WINDOW (4ull * 1024ull * 1024ull)          /* bytes in the window */
#define HEX_ROWS   ((int)(HEX_WINDOW / ED_HEX_ROW))    /* 262,144 */
#define HEX_ROW_H  20.0f
#define HEX_FONT   13.0f

struct UiHex {
    EdHex *r;
    uint32_t uid;                   /* the document: it makes the ids of the view */
    uint64_t base;                  /* the first byte of the window: a multiple of HEX_WINDOW */
    int mark;                       /* the row of the window that the offset field went to (-1: none) */
    float view_h;                   /* the height of the list in the last frame */
    char offset[40];
    char note[160];                 /* a message under the tools ("": none) */
    bool had_focus;                 /* a control of the view had the focus in the last frame */
    bool esc_prev;
};

UiHex *ui_hex_open(const wchar_t *path, uint32_t uid) {
    wchar_t api[ADDR_MAX];
    path_for_api(api, ADDR_MAX, path);
    EdHex *r = edhex_open(api);
    if (!r) return NULL;
    UiHex *h = calloc(1, sizeof *h);
    if (!h) { edhex_close(r); return NULL; }
    h->r = r;
    h->uid = uid;
    h->mark = -1;
    h->view_h = 400;
    return h;
}

void ui_hex_free(UiHex *h) {
    if (!h) return;
    edhex_close(h->r);
    free(h);
}

uint64_t ui_hex_size(const UiHex *h) { return h ? edhex_size(h->r) : 0; }

static BareId list_id(const UiHex *h) { return BARE_IDI("hex_list", h->uid); }

/* The rows of the window (the last window can have fewer). */
static int window_rows(const UiHex *h) {
    uint64_t size = edhex_size(h->r);
    if (size <= h->base) return 0;
    uint64_t rows = (size - h->base + ED_HEX_ROW - 1) / ED_HEX_ROW;
    return rows > (uint64_t)HEX_ROWS ? HEX_ROWS : (int)rows;
}

/* Moves the window to the byte at and puts its row in the middle of the view. */
static void go_to(UiHex *h, uint64_t at) {
    uint64_t size = edhex_size(h->r);
    if (!size) return;
    if (at >= size) at = size - 1;
    h->base = at / HEX_WINDOW * HEX_WINDOW;
    h->mark = (int)((at - h->base) / ED_HEX_ROW);
    float y = (float)h->mark * HEX_ROW_H - h->view_h / 2;
    bare_scroll_to(list_id(h), -1, y > 0 ? y : 0, true);
}

static int hex_digit(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

/* A hexadecimal offset: "1f400", "0x1F400", spaces and '_' between the digits are permitted. */
static bool parse_offset(const char *s, uint64_t *out) {
    while (*s == ' ') s++;
    if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) s += 2;
    uint64_t v = 0;
    int digits = 0;
    for (; *s; s++) {
        if (*s == ' ' || *s == '_') continue;
        int d = hex_digit(*s);
        if (d < 0 || (v >> 60)) return false;
        v = v * 16 + (uint64_t)d;
        digits++;
    }
    if (!digits) return false;
    *out = v;
    return true;
}

static void window_text(const UiHex *h, char *out, int cap) {
    uint64_t size = edhex_size(h->r);
    if (!size) { snprintf(out, (size_t)cap, "The file is empty."); return; }
    uint64_t end = h->base + HEX_WINDOW < size ? h->base + HEX_WINDOW : size;
    char total[32];
    fmt_size(total, sizeof total, size);
    snprintf(out, (size_t)cap, "Bytes %llx to %llx of %s", (unsigned long long)h->base, (unsigned long long)(end - 1),
             total);
}

bool ui_hex_draw(UiHex *h) {
    bool down = bare_key_down(BARE_KEY_ESCAPE);
    bool esc = down && !h->esc_prev;
    h->esc_prev = down;
    bool focus = false;
    uint64_t size = edhex_size(h->r);
    int rows = window_rows(h);
    char range[160];
    window_text(h, range, sizeof range);
    bare_column(.id = BARE_IDI("hex_view", h->uid), .width = BARE_GROW, .height = BARE_GROW, .gap = 6,
                .a11y = { .role = BARE_ROLE_GROUP, .label = "Hex view" }) {
        bare_row(.id = BARE_IDI("hex_tools", h->uid), .width = BARE_GROW, .height = 40, .gap = 6, .align = BARE_CENTER,
                 .a11y = { .role = BARE_ROLE_TOOLBAR, .label = "Hex view tools" }) {
            BareState s = ui_button(BARE_IDI("hex_prev", h->uid), IC_BACK, "Previous", h->base > 0, false);
            focus |= s.focused;
            if (s.clicked && h->base >= HEX_WINDOW) {
                h->base -= HEX_WINDOW;
                h->mark = -1;
                bare_scroll_to(list_id(h), -1, 0, true);
            }
            s = ui_button(BARE_IDI("hex_next", h->uid), IC_FORWARD, "Next", h->base + HEX_WINDOW < size, false);
            focus |= s.focused;
            if (s.clicked && h->base + HEX_WINDOW < size) {
                h->base += HEX_WINDOW;
                h->mark = -1;
                bare_scroll_to(list_id(h), -1, 0, true);
            }
            bare_text(range, .font = app.font, .size = 12, .color = L.muted, .nowrap = true, .ellipsis = true,
                      .shadow = L.text_shadow);
            bare_box(.width = BARE_GROW);
            BareBox box = { .padding = 7, .radius = L.liquid ? 10.0f : 4.0f, .color = L.field, .border = 1,
                            .border_color = L.field_border, .focus = { .border_color = L.accent } };
            BareState f = bare_input(h->offset, sizeof h->offset, .id = BARE_IDI("hex_offset", h->uid), .style = &box,
                                     .width = 190, .caret = L.accent, .placeholder = "Offset (hexadecimal)",
                                     .label = "Offset (hexadecimal)");
            focus |= f.focused;
            bool go = f.submitted && h->offset[0];
            s = ui_button(BARE_IDI("hex_go", h->uid), 0, "Go", h->offset[0] != 0 && size > 0, false);
            focus |= s.focused;
            go |= s.clicked;
            if (go) {
                uint64_t at;
                if (parse_offset(h->offset, &at)) {
                    h->note[0] = 0;
                    go_to(h, at);
                } else {
                    snprintf(h->note, sizeof h->note, "Type the offset as a hexadecimal number, for example 1f400.");
                }
            }
        }
        if (h->note[0])
            bare_text(h->note, .font = app.font, .size = 12, .color = L.text, .shadow = L.text_shadow);
        char head[96];
        snprintf(head, sizeof head, "%-*s  00 01 02 03 04 05 06 07  08 09 0a 0b 0c 0d 0e 0f  Text",
                 size > 0xFFFFFFFFull ? 12 : 8, "Offset");
        bare_row(.width = BARE_GROW, .height = 22, .pad = { 0, 9, 0, 9 }, .align = BARE_CENTER) {
            bare_text(head, .font = BARE_MONO, .size = HEX_FONT, .color = L.muted, .nowrap = true);
        }
        BareColor back = L.liquid && !app.high_contrast ? (L.dark ? BARE_RGB(26, 28, 38) : BARE_RGB(250, 250, 252))
                                                        : L.field;
        bare_column(.id = list_id(h), .width = BARE_GROW, .height = BARE_GROW, .scroll = BARE_SCROLL_Y,
                    .focusable = true, .radius = L.liquid ? 10.0f : 2.0f, .color = back, .border = 1,
                    .border_color = L.field_border, .focus = { .border_color = L.accent }, .pad = { 4, 0, 4, 0 },
                    .a11y = { .role = BARE_ROLE_LIST, .label = "Bytes" }) {
            BareState ls = bare_this();
            focus |= ls.focused;
            if (ls.rect.h > 0) h->view_h = ls.rect.h;
            if (ls.focused) {
                float y = ls.scroll.y, page = ls.rect.h > HEX_ROW_H * 2 ? ls.rect.h - HEX_ROW_H : HEX_ROW_H;
                float to = -1;
                if (bare_key_pressed(BARE_KEY_DOWN)) to = y + HEX_ROW_H;
                else if (bare_key_pressed(BARE_KEY_UP)) to = y > HEX_ROW_H ? y - HEX_ROW_H : 0;
                else if (bare_key_pressed(BARE_KEY_PAGE_DOWN)) to = y + page;
                else if (bare_key_pressed(BARE_KEY_PAGE_UP)) to = y > page ? y - page : 0;
                else if (bare_key_pressed(BARE_KEY_HOME)) go_to(h, 0);
                else if (bare_key_pressed(BARE_KEY_END) && size) go_to(h, size - 1);
                if (to >= 0) bare_scroll_to(list_id(h), -1, to, true);
            }
            bare_visible(i, rows, HEX_ROW_H) {
                char line[ED_HEX_ROW_TEXT];
                if (edhex_row(h->r, h->base + (uint64_t)i * ED_HEX_ROW, line, sizeof line) < 0)
                    snprintf(line, sizeof line, "The bytes here could not be read.");
                bool mark = i == h->mark;
                bare_row(.id = BARE_IDI("hex_row", (uint32_t)i), .width = BARE_GROW, .height = HEX_ROW_H,
                         .pad = { 0, 8, 0, 8 }, .align = BARE_CENTER, .color = mark ? L.accent_soft : BARE_CLEAR,
                         .a11y = { .role = BARE_ROLE_LIST_ITEM, .label = line, .selected = mark, .index = i + 1,
                                   .count = rows }) {
                    bare_text(line, .font = BARE_MONO, .size = HEX_FONT, .color = L.text, .nowrap = true);
                }
            }
        }
    }
    bool leave = esc && (focus || h->had_focus);
    h->had_focus = focus;
    return leave;
}
