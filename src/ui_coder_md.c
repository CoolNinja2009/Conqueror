/* ui_coder_md.c: the preview of a Markdown document next to its text (the reader is ed/edmd.c). It loads no picture and
 * follows no link by itself. Only the blocks near the view are drawn. */
#include "ui_coder.h"
#include "ui_commands.h"
#include "db.h"
#include "ed/edmd.h"
#include "plat/plat_launch.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SETTLE 0.15                     /* seconds without an edit before the text is read again */

static struct {
    bool on;
    uint32_t uid, changes;
    double edited;
    uint32_t seen;                      /* the changes at `edited` */
    EdMd m;
    float *h;                           /* the height of each block; 0: not drawn yet */
    float width;
    int links;                          /* the block whose links are listed, or -1 */
    int caret;                          /* the block of the caret in the last frame */
} V = { .links = -1, .caret = -1 };

bool coder_md_on(uint32_t uid) {
    CoderDoc d;
    return V.on && coder_doc(uid, &d) && d.doc && d.lang && !strcmp(edlang_name(d.lang), "Markdown");
}
bool coder_md_toggle(uint32_t uid) {
    CoderDoc d;
    if (!coder_doc(uid, &d) || !d.lang || strcmp(edlang_name(d.lang), "Markdown") != 0) { app_toast("The preview is for Markdown documents."); return false; }
    V.on = !V.on;
    db_set_bool("coder.preview", V.on);
    return true;
}
void coder_md_init(void) { V.on = db_get_bool("coder.preview", false); }
void coder_md_quit(void) {
    edmd_free(&V.m);
    free(V.h);
    V.h = NULL;
    V.uid = 0;
}

static void read_again(const CoderDoc *d) {
    EdMd old = V.m;
    float *h = NULL;
    edmd_parse(&V.m, &d->text);
    h = calloc((size_t)V.m.count + 1, sizeof *h);
    if (h && V.uid == d->uid)           /* the heights of the blocks above and below the edit stay */
        for (int i = 0; i < V.m.count && i < old.count; i++) h[i] = V.h[i];
    free(V.h);
    V.h = h;
    edmd_free(&old);
    if (V.uid != d->uid) V.caret = -1;
    V.uid = d->uid;
    V.changes = d->changes;
    V.links = -1;
}

/* The name of a heading in an address: "#two-words". */
static bool same_anchor(const EdMdBlock *b, const char *want) {
    char s[200];
    int k = 0;
    for (int i = 0; i < b->spans; i++)
        for (const char *p = V.m.spans[b->span + i].text; *p && k < (int)sizeof s - 1; p++) {
            unsigned char c = (unsigned char)*p;
            if (c >= 0x80 || isalnum(c) || c == '_' || c == '-') s[k++] = (char)tolower(c);
            else if (c == ' ') s[k++] = '-';
        }
    s[k] = 0;
    return !strcmp(s, want);
}

static void open_link(const CoderDoc *d, const char *url) {
    if (*url == '#') {
        for (int i = 0; i < V.m.count; i++)
            if (V.m.blocks[i].kind == ED_MD_HEADING && same_anchor(&V.m.blocks[i], url + 1)) { coder_go(d->uid, V.m.blocks[i].line, 0, 0); return; }
        app_toast("This document has no heading \"%s\".", url + 1);
        return;
    }
    wchar_t *w = malloc(sizeof *w * ADDR_MAX), *path = malloc(sizeof *path * ADDR_MAX);
    if (w && path) {
        if (!strncmp(url, "http://", 7) || !strncmp(url, "https://", 8) || !strncmp(url, "mailto:", 7)) {
            w_from_u8(w, ADDR_MAX, url, -1);
            if (!plat_launch_open(w, NULL)) app_toast("Couldn't open the link.");
        } else if (strstr(url, ":") || !d->path[0] || plat_is_sep((wchar_t)url[0])) {
            app_toast("Conqueror doesn't open links of this kind.");     /* only the web, and files next to this one */
        } else {
            char *t = _strdup(url);
            int k = 0;
            for (const char *p = url; t && *p && *p != '#' && *p != '?'; p++) {
                char hex[3] = { p[0] == '%' ? p[1] : 0, p[0] == '%' && p[1] ? p[2] : 0, 0 };
                if (hex[0] && hex[1] && isxdigit((unsigned char)hex[0]) && isxdigit((unsigned char)hex[1])) { t[k++] = (char)strtol(hex, NULL, 16); p += 2; }
                else t[k++] = *p == '/' ? (char)PLAT_SEPC : *p;
            }
            if (t) t[k] = 0;
            wchar_t dir[ADDR_MAX];
            w_from_u8(w, ADDR_MAX, t ? t : "", -1);
            if (plat_is_sep(w[0]) || wcschr(w, L':')) app_toast("Conqueror doesn't open links of this kind.");    /* %5C%5Cserver */
            else if (path_parent(d->path, dir, ADDR_MAX) && path_join(path, ADDR_MAX, dir, w) && plat_attrs(path) != PLAT_ATTR_INVALID) {
                coder_mark_place();
                ui_coder_open(path);
            } else app_toast("\"%s\" isn't there.", t ? t : url);
            free(t);
        }
    }
    free(w);
    free(path);
}

static void spans(const EdMdBlock *b, int cell, float size, int weight, BareColor color, float width) {
    BareTextStyle st = { .font = app.font, .size = size, .weight = weight, .color = color, .line_height = 1.45f };
    bare_column(.max_width = width) {
        bare_paragraph(.style = &st) {
            for (int i = 0; i < b->spans; i++) {
                const EdMdSpan *p = &V.m.spans[b->span + i];
                if (cell >= 0 && p->cell != cell) continue;
                bool mono = p->style & ED_MD_MONO, link = p->style & ED_MD_LINK, image = p->style & ED_MD_IMAGE;
                if (image) bare_span("\xF0\x9F\x96\xBC ", .size = size);
                bare_span(p->text, .font = mono ? BARE_MONO : app.font, .size = mono ? size * 0.92f : size,
                          .weight = p->style & ED_MD_BOLD ? BARE_SEMIBOLD : weight, .italic = (p->style & ED_MD_ITALIC) != 0,
                          .strike = (p->style & ED_MD_STRUCK) != 0, .underline = link,
                          .color = link ? L.accent : image ? L.muted : color, .background = mono ? L.hover : (BareColor){ 0 });
            }
        }
    }
}

static int links_of(const EdMdBlock *b, const char **first) {
    int n = 0;
    const char *last = NULL;
    for (int i = 0; i < b->spans; i++) {
        const EdMdSpan *p = &V.m.spans[b->span + i];
        if (!(p->style & (ED_MD_LINK | ED_MD_IMAGE)) || p->url == last) continue;
        if (!n++) *first = p->url;
        last = p->url;
    }
    return n;
}

static void block(const CoderDoc *d, int i, float width, const char **open) {
    const EdMdBlock *b = &V.m.blocks[i];
    const EdMdBlock *before = i ? b - 1 : NULL;
    bool tight = before && before->kind == b->kind && (b->kind == ED_MD_ITEM || b->kind == ED_MD_ROW);
    static const float sizes[] = { 24, 20, 17, 15, 14, 13 };
    const char *url = NULL;
    int nlinks = b->kind == ED_MD_CODE || b->kind == ED_MD_RULE ? 0 : links_of(b, &url);
    float left = (float)b->quote * 14 + (b->kind == ED_MD_HEADING ? 0 : (float)b->level * 20), w = width - left;
    BareColor text = b->quote ? L.muted : L.text;
    if (w < 80) w = 80;
    bare_column(.id = BARE_IDI("md_b", (uint32_t)i), .width = BARE_GROW, .pad = { tight ? (b->kind == ED_MD_ROW ? 0.0f : 3.0f) : i ? 12.0f : 0.0f, 0, 0, left },
                .cursor = nlinks ? BARE_CURSOR_HAND : BARE_CURSOR_DEFAULT) {
        BareState s = bare_this();
        if (s.rect.h > 0) V.h[i] = s.rect.h;
        if (s.clicked && nlinks == 1) *open = url;
        else if (s.clicked && nlinks) V.links = V.links == i ? -1 : i;
        if (b->quote) bare_box(.position = BARE_ABSOLUTE, .x = left - 12, .y = tight ? 0.0f : 12.0f, .width = 3, .height = s.rect.h - (tight ? 0 : 12), .radius = 1.5f, .color = L.hairline);
        switch (b->kind) {
        case ED_MD_HEADING:
            spans(b, -1, sizes[b->level - 1], BARE_SEMIBOLD, L.text, w);
            if (b->level <= 2) bare_box(.width = BARE_GROW, .height = 1, .color = L.hairline);
            break;
        case ED_MD_ITEM:
            bare_row(.gap = 8) {
                char mark[16];
                snprintf(mark, sizeof mark, "%s", b->task == 1 ? "\xE2\x98\x91" : b->task == 0 ? "\xE2\x98\x90" : b->mark);
                bare_row(.width = 18, .justify = BARE_END) { bare_text(mark, .font = app.font, .size = 13.5f, .color = L.muted, .line_height = 1.45f, .nowrap = true); }
                spans(b, -1, 13.5f, BARE_REGULAR, b->task == 1 ? L.muted : text, w - 28);
            }
            break;
        case ED_MD_CODE:
            bare_column(.id = BARE_IDI("md_code", (uint32_t)i), .width = BARE_GROW, .pad = { 8, 12, 8, 12 }, .radius = 6, .color = L.hover, .scroll = BARE_SCROLL_X) {
                bare_text(b->code, .font = BARE_MONO, .size = 12.5f, .color = L.text, .line_height = 1.45f, .nowrap = true);
            }
            break;
        case ED_MD_RULE: bare_box(.width = BARE_GROW, .height = 1, .color = L.hairline); break;
        case ED_MD_ROW: {
            float cw = b->cells ? w / (float)b->cells : w;
            bare_row(.width = BARE_GROW, .color = b->head ? L.hover : BARE_CLEAR) {
                for (int c = 0; c < b->cells; c++)
                    bare_column(.width = cw, .pad = { 5, 8, 5, 8 }, .clip = true) { spans(b, c, 13, b->head ? BARE_SEMIBOLD : BARE_REGULAR, text, cw - 16); }
            }
            bare_box(.width = BARE_GROW, .height = 1, .color = L.hairline);
            break;
        }
        default: spans(b, -1, 13.5f, BARE_REGULAR, text, w);
        }
        if (V.links == i) {             /* more than one link: the user chooses */
            const char *last = NULL;
            for (int k = 0; k < b->spans; k++) {
                const EdMdSpan *p = &V.m.spans[b->span + k];
                if (!(p->style & (ED_MD_LINK | ED_MD_IMAGE)) || p->url == last) continue;
                last = p->url;
                char label[120];
                snprintf(label, sizeof label, "%s", p->url);
                for (size_t z = strlen(label); z == sizeof label - 1 && z && ((unsigned char)label[z - 1] & 0x80); ) label[--z] = 0;
                if (ui_button(BARE_IDI("md_link", (uint32_t)(b->span + k)), IC_LINK, label, true, false).clicked) *open = p->url;
            }
        }
    }
    (void)d;
}

/* A guess for a block that was not drawn yet. */
static float guess(const EdMdBlock *b, float width) {
    if (b->kind == ED_MD_CODE) return (float)b->lines * 18 + 28;
    int n = 0;
    for (int i = 0; i < b->spans; i++) n += (int)strlen(V.m.spans[b->span + i].text);
    return (float)(1 + (int)((float)n * 7 / (width > 80 ? width : 80))) * 20 + 12;
}

void coder_md_draw(uint32_t uid) {
    CoderDoc d;
    const char *open = NULL;
    if (!coder_doc(uid, &d) || !d.doc) return;
    if (V.uid != uid) { V.seen = d.changes; read_again(&d); }
    else if (V.changes != d.changes) {
        if (V.seen != d.changes) { V.seen = d.changes; V.edited = bare_time(); }
        double left = V.edited + SETTLE - bare_time();
        if (left <= 0) read_again(&d); else bare_wake_in((float)left);
    }
    char label[NAME_MAX_U8 + 24];
    snprintf(label, sizeof label, "Preview of \"%s\"", d.name);
    BareId id = BARE_IDI("md_view", uid);
    bare_column(.id = id, .width = BARE_GROW, .height = BARE_GROW, .scroll = BARE_SCROLL_Y, .focusable = true, .pad = { 16, 20, 24, 20 },
                .radius = L.liquid ? 10.0f : 2.0f, .color = coder_card_color(), .border = 1, .border_color = L.field_border, .focus = { .border_color = L.accent },
                .a11y = { .role = BARE_ROLE_PANE, .label = label }) {
        BareState s = bare_this();
        float width = s.rect.w - 42, y = 0, gap = 0, top = s.scroll.y - 400, end = s.scroll.y + s.rect.h + 400;
        if (width != V.width && V.h) {
            V.width = width;
            memset(V.h, 0, sizeof *V.h * (size_t)V.m.count);
        }
        int line = bare_doc_caret(d.doc).line, at = -1;
        float at_y = 0;
        for (int i = 0; V.h && i < V.m.count; i++) {
            float h = V.h[i] > 0 ? V.h[i] : guess(&V.m.blocks[i], width);
            if (V.m.blocks[i].line <= line) { at = i; at_y = y; }
            if (y + h >= top && y <= end) {
                if (gap > 0) bare_box(.width = 1, .height = gap);
                gap = 0;
                block(&d, i, width, &open);
            } else gap += h;
            y += h;
        }
        if (gap > 0) bare_box(.width = 1, .height = gap);
        if (!V.m.count) bare_text("The document is empty.", .font = app.font, .size = 13, .color = L.faint);
        if (at != V.caret) {            /* the preview follows the caret, when its block is not in the view */
            if (at >= 0 && V.caret >= 0 && (at_y < s.scroll.y || at_y > s.scroll.y + s.rect.h - 80)) bare_scroll_to(id, -1, at_y > 60 ? at_y - 60 : 0, false);
            V.caret = at;
        }
    }
    if (open) {                         /* the list of blocks can change now */
        char *u = _strdup(open);
        if (u) open_link(&d, u);
        free(u);
    }
}
