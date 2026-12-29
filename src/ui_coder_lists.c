/* ui_coder_lists.c: what the user sees of a language server (ui_coder_lsp.c): the panel with problems, definitions and
 * references below the text, the hover card, the sheet that asks for trust, and the rename with its review. */
#include "ui_coder.h"
#include "ui_commands.h"
#include "plat/plat_sync.h"
#include "words.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define ROW_H 26.0f
#define PANEL_H 190.0f

#define SHEET(idv, lbl, w)                                                                                           \
    bare_stack(.id = BARE_ID(idv "_scrim"), .position = BARE_ABSOLUTE, .width = BARE_GROW, .height = BARE_GROW,       \
               .a11y = { .role = BARE_ROLE_DIALOG, .label = (lbl) }, .align = BARE_CENTER,                          \
               .color = BARE_RGBA(0, 0, 0, L.liquid ? 60 : 110))                                                     \
    bare_column(.id = BARE_ID(idv), .width = (w), .padding = 22, .gap = 12, .radius = L.liquid ? 26.0f : 8.0f,         \
                .glass = L.liquid ? L.glass_menu : (BareGlass){ 0 }, .color = L.liquid ? BARE_CLEAR : L.bar,           \
                .border = 1, .border_color = L.edge, .shadow = L.float_shadow, .animate = L.ui)

static void body_text(const char *s, float size, BareColor c) { bare_text(s, .font = app.font, .size = size, .color = c, .shadow = L.text_shadow); }
static void title_text(const char *s) { bare_text(s, .font = app.font, .size = 16, .weight = BARE_SEMIBOLD, .color = L.text, .shadow = L.text_shadow); }

/* A line of a text without its indent, as a new string. */
static char *trimmed(const char *s, int n) {
    while (n && (*s == ' ' || *s == '\t')) { s++; n--; }
    if (n > 300) { n = 300; while (n && ((unsigned char)s[n] & 0xC0) == 0x80) n--; }
    char *o = malloc((size_t)n + 1);
    if (!o) return NULL;
    memcpy(o, s, (size_t)n);
    o[n] = 0;
    for (char *p = o; *p; p++) if ((unsigned char)*p < 0x20) *p = ' ';
    return o;
}

/* ---- lines of files that are not open ---------------------------------------------------------------------------- */

typedef struct Want { wchar_t *path; int line; char *text; } Want;
typedef struct Reader { Want *v; int n; PlatAtomic cancel, done, refs; } Reader;

static void reader_drop(Reader *r) {
    if (!r || plat_atomic_dec(&r->refs) > 0) return;
    for (int i = 0; i < r->n; i++) { free(r->v[i].path); free(r->v[i].text); }
    free(r->v);
    free(r);
}
static unsigned reader_main(void *arg) {
    Reader *r = arg;
    EdLoad *f = NULL;
    for (int i = 0; i < r->n && !plat_atomic_get(&r->cancel); i++) {
        if (!i || !f || wcscmp(r->v[i].path, r->v[i - 1].path) != 0) {
            edload_free(f);
            f = edload_read(r->v[i].path, 0, &r->cancel);
        }
        if (!f || !f->text) continue;
        const char *p = f->text, *e;
        for (int k = 0; p && k < r->v[i].line; k++) { p = strchr(p, '\n'); if (p) p++; }
        if (!p) continue;
        e = strchr(p, '\n');
        r->v[i].text = trimmed(p, e ? (int)(e - p) : (int)strlen(p));
    }
    edload_free(f);
    plat_atomic_set(&r->done, 1);
    reader_drop(r);
    bare_wake();
    return 0;
}

/* ---- the panel --------------------------------------------------------------------------------------------------- */

typedef struct Spot { wchar_t *path; int line, col, len; char *text; char name[200]; } Spot;
static struct {
    int mode;                           /* 0: closed, 1: problems, 2: places */
    char title[64];
    Spot *v;
    int n;
    bool utf16;
    Reader *reader;
    int hot;
    bool focus;
} G;

static void places_free(void) {
    if (G.reader) { plat_atomic_set(&G.reader->cancel, 1); reader_drop(G.reader); G.reader = NULL; }
    for (int i = 0; i < G.n; i++) { free(G.v[i].path); free(G.v[i].text); }
    free(G.v);
    G.v = NULL;
    G.n = 0;
}

void coder_places_show(const char *title, EdLspPlace *p, int n, bool utf8) {
    places_free();
    G.v = calloc((size_t)n, sizeof *G.v);
    Reader *r = calloc(1, sizeof *r);
    if (r) r->v = calloc((size_t)n, sizeof *r->v);
    if (!G.v || !r || !r->v) { edlsp_places_free(p, n); if (r) { free(r->v); free(r); } return; }
    for (int i = 0; i < n; i++) {
        Spot *o = &G.v[G.n++];
        *o = (Spot){ p[i].path, p[i].at.line, p[i].at.col, p[i].at.end_line == p[i].at.line ? p[i].at.end_col - p[i].at.col : 0, NULL, "" };
        p[i].path = NULL;
        u8_from_w(o->name, sizeof o->name, path_leaf(o->path), -1);
        CoderDoc d;
        if (coder_find(o->path, &d) && d.doc && o->line < bare_doc_lines(d.doc)) {
            int len;
            const char *s = bare_doc_line(d.doc, o->line, &len);
            o->text = trimmed(s, len);
        } else {
            wchar_t *w = w_dup(o->path);
            if (w) r->v[r->n++] = (Want){ w, o->line, NULL };
        }
    }
    edlsp_places_free(p, n);
    G.mode = 2;
    G.utf16 = !utf8;
    G.hot = 0;
    G.focus = true;
    snprintf(G.title, sizeof G.title, "%s", title);
    r->refs = 2;
    if (r->n && plat_thread_detach(reader_main, r)) G.reader = r;
    else { r->refs = 1; reader_drop(r); }
}

static void panel_close(void) { G.mode = 0; places_free(); coder_focus_text(); }

void coder_problems_toggle(void) {
    if (G.mode == 1) { panel_close(); return; }
    places_free();
    G.mode = 1;
    G.hot = 0;
    G.focus = true;
}

typedef struct Prob { uint32_t uid; const char *name; const CoderNote *n; } Prob;

static void row(int i, int count, uint32_t icon, BareColor tint, const char *name, int line, const char *text, bool *go) {
    char where[240], label[600];
    bool hot = i == G.hot;
    snprintf(where, sizeof where, "%s:%d", name, line + 1);
    snprintf(label, sizeof label, "%s, line %d: %s", name, line + 1, text ? text : "");
    char *nl = strchr(label, '\n');
    if (nl) *nl = 0;
    bare_row(.id = BARE_IDI("cl_row", (uint32_t)i), .width = BARE_GROW, .height = ROW_H, .pad = { 0, 10, 0, 10 }, .gap = 10,
             .align = BARE_CENTER, .radius = L.liquid ? 8.0f : 4.0f, .color = hot ? L.sel : BARE_CLEAR,
             .hover = { .color = hot ? L.sel_hover : L.hover },
             .a11y = { .role = BARE_ROLE_LIST_ITEM, .label = label, .selected = hot, .index = i + 1, .count = count }) {
        if (bare_this().clicked) { G.hot = i; *go = true; }
        ui_icon(icon, 13, tint);
        bare_row(.width = 190, .clip = true) {
            bare_text(where, .font = app.font, .size = 12, .color = L.muted, .nowrap = true, .ellipsis = true, .shadow = L.text_shadow);
        }
        bare_row(.width = BARE_GROW, .clip = true) {
            char one[320];
            snprintf(one, sizeof one, "%s", text ? text : "");
            nl = strchr(one, '\n');
            if (nl) *nl = 0;
            bare_text(one, .font = G.mode == 2 ? BARE_MONO : app.font, .size = 12, .color = L.text, .nowrap = true, .ellipsis = true,
                      .shadow = L.text_shadow);
        }
    }
}

void coder_panel_draw(void) {
    if (!G.mode) return;
    static Prob *v;
    enum { PROBS = 2000 };
    int n = 0;
    if (G.mode == 1) {
        if (!v) v = malloc(sizeof *v * PROBS);
        CoderDoc cur, d;
        uint32_t first = coder_visible(&cur) ? cur.uid : 0;
        for (int pass = 0; v && pass < 2; pass++)       /* the document on the screen first */
            for (int i = 0; i < coder_count(); i++) {
                int k;
                if (!coder_at(i, &d) || (d.uid == first) != (pass == 0)) continue;
                const CoderNote *p = coder_lsp_notes(d.uid, &k);
                for (int j = 0; j < k && n < PROBS; j++) v[n++] = (Prob){ d.uid, d.name, &p[j] };
            }
    } else {
        n = G.n;
        if (G.reader && plat_atomic_get(&G.reader->done)) {
            Reader *r = G.reader;
            for (int i = 0, k = 0; i < r->n; i++) {     /* the same order in both */
                while (k < G.n && (G.v[k].text || G.v[k].line != r->v[i].line || wcscmp(G.v[k].path, r->v[i].path) != 0)) k++;
                if (k < G.n) { G.v[k].text = r->v[i].text ? r->v[i].text : _strdup(""); r->v[i].text = NULL; k++; }
            }
            G.reader = NULL;
            reader_drop(r);
        }
    }
    if (G.hot >= n) G.hot = n ? n - 1 : 0;
    bool go = false, close = false;
    char title[120];
    snprintf(title, sizeof title, "%s: %d", G.mode == 1 ? "Problems" : G.title, n);
    BareId list = BARE_ID("cl_list");
    if (G.focus) { G.focus = false; bare_focus(list); }
    bare_column(.id = BARE_ID("cl_panel"), .width = BARE_GROW, .height = PANEL_H, .pad = { 4, 8, 4, 8 }, .gap = 2,
                .a11y = { .role = BARE_ROLE_PANE, .label = G.mode == 1 ? "Problems" : G.title }) {
        bare_row(.width = BARE_GROW, .height = 28, .align = BARE_CENTER, .pad = { 0, 0, 0, 8 }) {
            bare_row(.width = BARE_GROW) {
                bare_text(title, .font = app.font, .size = 12, .weight = BARE_SEMIBOLD, .color = L.muted, .shadow = L.text_shadow);
            }
            if (ui_icon_button(BARE_ID("cl_close"), IC_CLOSE, true, "Close list").clicked) close = true;
        }
        bare_column(.id = list, .width = BARE_GROW, .height = BARE_GROW, .scroll = BARE_SCROLL_Y, .focusable = true,
                    .radius = L.liquid ? 10.0f : 4.0f, .border = 1, .border_color = L.hairline, .focus = { .border_color = L.accent },
                    .pad = { 3, 3, 3, 3 }, .a11y = { .role = BARE_ROLE_LIST, .label = G.mode == 1 ? "Problems" : G.title }) {
            BareState ls = bare_this();
            if (ls.focused) {
                int to = G.hot;
                if (bare_key_pressed(BARE_KEY_DOWN)) to++;
                if (bare_key_pressed(BARE_KEY_UP)) to--;
                if (bare_key_pressed(BARE_KEY_HOME)) to = 0;
                if (bare_key_pressed(BARE_KEY_END)) to = n - 1;
                if (to >= 0 && to < n && to != G.hot) {
                    G.hot = to;
                    float top = (float)to * ROW_H, view = ls.rect.h - 8;
                    if (top < ls.scroll.y) bare_scroll_to(list, -1, top, true);
                    else if (view > ROW_H && top + ROW_H > ls.scroll.y + view) bare_scroll_to(list, -1, top + ROW_H - view, true);
                }
                if (bare_key_pressed(BARE_KEY_ENTER)) go = true;
                if (coder_escape()) close = true;
            }
            if (!n) {
                bare_row(.pad = { 8, 10, 8, 10 }) { body_text(G.mode == 1 ? "No problems." : "Nothing found.", 12, L.faint); }
            }
            bare_visible(i, n, ROW_H) {
                if (G.mode == 1) {
                    const CoderNote *p = v[i].n;
                    row(i, n, p->severity <= 2 ? IC_WARN : IC_INFO, p->severity == 1 ? L.danger : p->severity == 2 ? L.warn : L.muted,
                        v[i].name, p->line, p->text, &go);
                } else {
                    row(i, n, IC_DOC, L.muted, G.v[i].name, G.v[i].line, G.v[i].text, &go);
                }
            }
        }
    }
    if (close) { panel_close(); return; }
    if (!go || G.hot >= n) return;
    coder_mark_place();
    if (G.mode == 1) coder_go(v[G.hot].uid, v[G.hot].n->line, v[G.hot].n->col, v[G.hot].n->end - v[G.hot].n->col);
    else coder_go_path(G.v[G.hot].path, G.v[G.hot].line, G.v[G.hot].col, G.v[G.hot].len, G.utf16);
}

/* ---- the hover card ---------------------------------------------------------------------------------------------- */

static struct {
    uint32_t uid;                       /* 0: nothing */
    BareTextPos at, caret;
    uint32_t changes;
    bool fixed;                         /* at the caret, from the keyboard */
    bool asked, shown;
    double since;
    BareRect rect;
    int severity;
    char problem[1200], text[3000];
} H;

static void hover_off(void) {
    if (H.asked) coder_lsp_hover_stop();
    memset(&H, 0, sizeof H);
}

static void hover_fill(uint32_t uid, BareTextPos at) {
    int n, k = 0;
    const CoderNote *v = coder_lsp_notes(uid, &n);
    H.problem[0] = 0;
    H.severity = 9;
    for (int i = 0; i < n && k < (int)sizeof H.problem - 1; i++) {
        if (v[i].line != at.line || at.col < v[i].col || at.col > (v[i].end > v[i].col ? v[i].end : v[i].col + 1)) continue;
        int w = snprintf(H.problem + k, sizeof H.problem - (size_t)k, "%s%s", k ? "\n" : "", v[i].text);
        k = w < 0 || k + w >= (int)sizeof H.problem ? (int)sizeof H.problem - 1 : k + w;
        if (v[i].severity < H.severity) H.severity = v[i].severity;
    }
    H.asked = coder_lsp_can_hover(uid);
    if (H.asked) coder_lsp_hover(uid, at);
    H.shown = true;
}

void coder_hover_text(uint32_t uid, BareTextPos at, const char *text) {
    if (H.uid != uid || H.at.line != at.line || H.at.col != at.col) return;
    H.asked = false;
    snprintf(H.text, sizeof H.text, "%s", text);
    if (H.fixed) {
        if (H.text[0] || H.problem[0]) bare_announce(H.problem[0] ? H.problem : H.text, false);
        else app_toast("There is nothing to show for this place.");
    }
}

void coder_hover_at_caret(uint32_t uid) {
    CoderDoc d;
    hover_off();
    if (!coder_doc(uid, &d) || !d.doc) return;
    H.uid = uid;
    H.fixed = true;
    H.at = H.caret = bare_doc_caret(d.doc);
    H.changes = d.changes;
    hover_fill(uid, H.at);
    if (!H.asked) {
        if (H.problem[0]) bare_announce(H.problem, false);
        else { app_toast("There is nothing to show for this place."); hover_off(); }
    }
}

void coder_hover_after(uint32_t uid) {
    CoderDoc d;
    if (!coder_doc(uid, &d) || !d.doc) return;
    BareTextPos at, caret = bare_doc_caret(d.doc);
    BareRect r;
    if (H.uid && H.uid != uid) {        /* the other document of the two that are side by side */
        if (H.fixed || !bare_editor_hover(d.doc, &at, &r)) return;
        hover_off();
    }
    if (H.uid && (H.changes != d.changes || (H.fixed && (caret.line != H.caret.line || caret.col != H.caret.col)))) hover_off();
    if (coder_complete_shown()) { hover_off(); return; }
    if (H.fixed) { bare_editor_caret(d.doc, &H.rect); return; }
    if (!bare_editor_hover(d.doc, &at, &r)) { if (H.uid) hover_off(); return; }
    if (H.uid) {                        /* the same word is the same place */
        int n;
        const char *s = bare_doc_line(d.doc, at.line, &n);
        bool same = at.line == H.at.line && (at.col == H.at.col || edwords_start(s, at.col < n ? at.col + 1 : n) == edwords_start(s, H.at.col < n ? H.at.col + 1 : n));
        if (!same) hover_off();
    }
    if (!H.uid) {
        int n;
        coder_lsp_notes(uid, &n);
        if (!n && !coder_lsp_can_hover(uid)) return;
        H.uid = uid;
        H.at = at;
        H.caret = caret;
        H.changes = d.changes;
        H.since = bare_time();
        H.rect = r;
    }
    if (!H.shown) {
        double left = H.since + 0.5 - bare_time();
        if (left > 0) bare_wake_in((float)left);
        else hover_fill(uid, H.at);
    }
}

bool coder_hover_key(int key) {         /* a key ends the card at the caret; Escape does nothing else then */
    if (!H.fixed) return false;
    hover_off();
    return key == BARE_KEY_ESCAPE;
}

void coder_hover_draw(void) {
    CoderDoc d;
    if (!H.shown || (!H.problem[0] && !H.text[0])) return;
    if (!coder_visible(&d) || d.uid != H.uid) { hover_off(); return; }
    static float height;
    float w = 560 < app.win.x - 40 ? 560 : app.win.x - 40, x = H.rect.x, y = H.rect.y + H.rect.h + 4;
    if (x + w > app.win.x - 10) x = app.win.x - 10 - w;
    if (x < 10) x = 10;
    if (height > 0 && y + height > app.win.y - 10) y = H.rect.y - height - 4;
    if (y < 10) y = 10;
    bare_column(.id = BARE_ID("ch_card"), .position = BARE_ABSOLUTE, .x = x, .y = y, .max_width = w, .max_height = 300, .clip = true,
                .pad = { 8, 12, 8, 12 }, .gap = 6, .passthrough = true, .radius = L.liquid ? 10.0f : 6.0f,
                .color = coder_card_color(), .border = 1, .border_color = L.edge,
                .shadow = L.float_shadow, .a11y = { .role = BARE_ROLE_TOOLTIP, .label = H.problem[0] ? H.problem : H.text }) {
        height = bare_this().rect.h;
        if (H.problem[0]) {
            bare_row(.gap = 8) {
                ui_icon(H.severity <= 2 ? IC_WARN : IC_INFO, 13, H.severity == 1 ? L.danger : H.severity == 2 ? L.warn : L.muted);
                bare_column(.max_width = w - 50) { bare_text(H.problem, .font = app.font, .size = 12.5f, .color = L.text); }
            }
        }
        if (H.problem[0] && H.text[0]) bare_box(.width = BARE_GROW, .height = 1, .color = L.hairline);
        if (H.text[0]) bare_text(H.text, .font = BARE_MONO, .size = 12, .color = L.text);
    }
}

bool coder_problem_go(uint32_t uid, int dir) {
    CoderDoc d;
    int n, to = -1;
    if (!coder_doc(uid, &d) || !d.doc) return false;
    const CoderNote *v = coder_lsp_notes(uid, &n);
    if (!n) { app_toast("\"%s\" has no problems.", d.name); return false; }
    BareTextPos at = bare_doc_caret(d.doc);
    int sel;
    bare_doc_selected(d.doc, &sel);
    if (sel) at.col -= sel < at.col ? sel : at.col;     /* the start of the problem that is selected now */
    for (int i = 0; i < n; i++) {
        bool after = v[i].line > at.line || (v[i].line == at.line && v[i].col > at.col);
        bool before = v[i].line < at.line || (v[i].line == at.line && v[i].col < at.col);
        if (dir > 0 && after) { to = i; break; }
        if (dir < 0 && before) to = i;
    }
    if (to < 0) to = dir > 0 ? 0 : n - 1;
    coder_go(uid, v[to].line, v[to].col, v[to].end - v[to].col);
    bare_announce(v[to].text, false);
    return true;
}

/* ---- the trust sheet --------------------------------------------------------------------------------------------- */

static struct { uint32_t uid; int frames; } T;

void coder_trust_open(uint32_t uid) {
    CoderServer s;
    coder_lsp_state(uid, &s);
    if (s.state == CODER_SERVER_NONE) { app_toast("There is no language server for this document."); return; }
    if (s.state == CODER_SERVER_MISSING) { app_toast("%s isn't on this PC. Install it, then open the file again.", s.name); return; }
    T.uid = uid;
    T.frames = 0;
}

static void trust_sheet(bool top) {
    CoderServer s;
    coder_lsp_state(T.uid, &s);
    if (s.state <= CODER_SERVER_MISSING) { T.uid = 0; return; }
    bool ask = s.state == CODER_SERVER_ASK, failed = s.state == CODER_SERVER_FAILED;
    char folder[300], path[1200], title[400], text[500];
    int pressed = top && coder_escape() ? 1 : 0;
    u8_from_w(folder, sizeof folder, path_leaf(s.root), -1);
    u8_from_w(path, sizeof path, s.root, -1);
    if (ask) snprintf(title, sizeof title, "Trust \"%s\"?", folder);
    else if (failed) snprintf(title, sizeof title, "%s stopped", s.name);
    else snprintf(title, sizeof title, "You trust \"%s\"", folder);
    if (failed) snprintf(text, sizeof text, "It ended %s%s", s.why && s.why[0] ? "with this message: " : "without a message.", s.why ? s.why : "");
    else snprintf(text, sizeof text, "%s shows problems, definitions and better completions. It can run programs and settings from this folder. "
                  "Trust it only if you know where its files come from.", s.name);
    T.frames++;
    SHEET("ct_sheet", title, 500) {
        title_text(title);
        body_text(path, 12, L.muted);
        body_text(text, L.font, L.text);
        bare_row(.width = BARE_GROW, .gap = 8, .justify = BARE_END) {
            if (ui_button(BARE_ID("ct_cancel"), 0, ask ? "Cancel" : "Close", true, false).clicked) pressed = 1;
            if (!ask && ui_button(BARE_ID("ct_stop"), 0, "Stop trusting", true, false).clicked) pressed = 3;
            if (ask && ui_button(BARE_ID("ct_go"), 0, "Trust folder", true, true).clicked) pressed = 2;
            if (failed && ui_button(BARE_ID("ct_again"), 0, "Start again", true, true).clicked) pressed = 4;
        }
    }
    if (T.frames == 2) bare_focus(BARE_ID("ct_cancel"));
    if (!pressed) return;
    if (pressed == 2) coder_trust(s.root, true);
    if (pressed == 3) coder_trust(s.root, false);
    if (pressed == 4) coder_lsp_restart(T.uid);
    T.uid = 0;
    coder_focus_text();
}

/* ---- rename ------------------------------------------------------------------------------------------------------ */

typedef struct RFile { uint32_t uid, changes; EdLoad *load; char name[200]; bool failed; } RFile;
typedef struct RRow { int file, line, count; char *text; } RRow;   /* line -1: the heading of the file */
enum { REN_NONE, REN_FIELD, REN_WAIT, REN_READ, REN_REVIEW, REN_WRITE };
static struct {
    int state, frames;
    uint32_t uid;
    BareTextPos at;
    char old[200], to[200], note[400];
    EdLspFile *files;
    int n;
    bool utf8;
    RFile *rf;
    RRow *rows;
    int nrows, changes, open, closed;
    PlatThread *thread;
    PlatAtomic done, cancel;
} N;

static unsigned read_main(void *arg) {
    (void)arg;
    for (int i = 0; i < N.n && !plat_atomic_get(&N.cancel); i++)
        if (!N.rf[i].uid) N.rf[i].load = edload_read(N.files[i].path, 0, &N.cancel);
    plat_atomic_set(&N.done, 1);
    bare_wake();
    return 0;
}

/* A text in memory as the lines of a save. */
typedef struct Flat { const char *s; size_t *at; int n; } Flat;
static int flat_count(void *u) { return ((Flat *)u)->n; }
static const char *flat_line(void *u, int i, int *len) {
    Flat *f = u;
    *len = (int)(f->at[i + 1] - f->at[i] - 1);
    return f->s + f->at[i];
}

static bool write_file(EdLspFile *f, EdLoad *l) {
    size_t len;
    char *t = edlsp_apply(l->text, l->len, f->edits, f->count, N.utf8, &len);
    Flat fl = { t, NULL, 1 };
    for (size_t i = 0; t && i < len; i++) fl.n += t[i] == '\n';
    fl.at = t ? malloc(sizeof *fl.at * ((size_t)fl.n + 1)) : NULL;
    bool ok = fl.at != NULL;
    if (ok) {
        int k = 0;
        fl.at[k++] = 0;
        for (size_t i = 0; i < len; i++) if (t[i] == '\n') fl.at[k++] = i + 1;
        fl.at[k] = len + 1;
        EdText text = { &fl, flat_count, flat_line };
        EdSaveArgs a = { .text = &text, .map = &l->map };
        ok = edfile_save_text(f->path, &l->info, &a) == ED_SAVE_OK;   /* the file must be the same as at the read */
    }
    free(fl.at);
    free(t);
    return ok;
}

static unsigned write_main(void *arg) {
    (void)arg;
    for (int i = 0; i < N.n; i++) if (N.rf[i].load) N.rf[i].failed = !write_file(&N.files[i], N.rf[i].load);
    plat_atomic_set(&N.done, 1);
    bare_wake();
    return 0;
}

static void rename_close(void) {
    plat_atomic_set(&N.cancel, 1);
    if (N.thread) { plat_thread_join(N.thread, PLAT_FOREVER); plat_thread_free(N.thread); }   /* a read stops at the cancel */
    for (int i = 0; i < N.nrows; i++) free(N.rows[i].text);
    for (int i = 0; N.rf && i < N.n; i++) edload_free(N.rf[i].load);
    free(N.rows);
    free(N.rf);
    edlsp_files_free(N.files, N.n);
    memset(&N, 0, sizeof N);
}

void coder_rename_open(uint32_t uid) {
    CoderDoc d;
    if (N.state || !coder_lsp_can_rename(uid) || !coder_doc(uid, &d) || !d.doc) return;
    BareTextPos at = bare_doc_caret(d.doc);
    int n, a, b;
    const char *s = bare_doc_line(d.doc, at.line, &n);
    a = edwords_start(s, at.col);
    for (b = at.col; b < n && edwords_byte((unsigned char)s[b]); b++) {}
    if (a == b || b - a >= (int)sizeof N.old) { app_toast("Put the caret on a name first."); return; }
    N.state = REN_FIELD;
    N.uid = uid;
    N.at = (BareTextPos){ at.line, a };
    snprintf(N.old, sizeof N.old, "%.*s", b - a, s + a);
    snprintf(N.to, sizeof N.to, "%s", N.old);
}

/* Back to the field with the name: nothing of the last answer stays. */
static void rename_again(void) {
    for (int i = 0; i < N.nrows; i++) free(N.rows[i].text);
    for (int i = 0; N.rf && i < N.n; i++) edload_free(N.rf[i].load);
    free(N.rows);
    free(N.rf);
    edlsp_files_free(N.files, N.n);
    N.rows = NULL;
    N.rf = NULL;
    N.files = NULL;
    N.n = N.nrows = N.changes = N.open = N.closed = 0;
    N.state = REN_FIELD;
    N.frames = 0;
}

void coder_rename_failed(const char *why) {
    if (N.state != REN_WAIT) return;
    N.state = REN_FIELD;
    N.frames = 0;
    snprintf(N.note, sizeof N.note, "Couldn't rename: %s.", why);
}

static void add_row(int file, int line, int count, char *text) {
    if (N.nrows % 64 == 0) {
        RRow *p = realloc(N.rows, sizeof *p * (size_t)(N.nrows + 64));
        if (!p) { free(text); return; }
        N.rows = p;
    }
    N.rows[N.nrows++] = (RRow){ file, line, count, text };
}

/* The line as it is after the edits from k on that are in this line only. */
static char *new_line(const char *s, int len, const EdLspFile *f, int k) {
    EdLspEdit e[64];
    int n = 0, line = f->edits[k].at.line;
    for (; k < f->count && n < 64 && f->edits[k].at.line == line && f->edits[k].at.end_line == line; k++) {
        e[n] = f->edits[k];
        e[n++].at.line = 0;
        e[n - 1].at.end_line = 0;
    }
    size_t out;
    char *t = n ? edlsp_apply(s, (size_t)len, e, n, N.utf8, &out) : NULL;
    if (!t) return trimmed(s, len);
    char *o = trimmed(t, (int)strcspn(t, "\n"));
    free(t);
    return o;
}

/* All texts are here: the rows of the review. A file that Conqueror can't change stops the rename. */
/* The place of a change has the old name. If not, the server knows an older text of a file that is not open. */
static bool old_name_at(const char *s, int len, const EdLspEdit *e) {
    if (e->at.line != e->at.end_line || !N.old[0]) return e->at.line == e->at.end_line;
    int a = edlsp_bytes(s, len, e->at.col, N.utf8), b = edlsp_bytes(s, len, e->at.end_col, N.utf8), n = (int)strlen(N.old);
    if (a == b) return true;            /* only new text */
    for (int i = a; i + n <= b; i++) if (!memcmp(s + i, N.old, (size_t)n)) return true;
    return false;
}

static void review_make(void) {
    for (int i = 0; i < N.n; i++) {
        CoderDoc d = { 0 };
        const char *bad = NULL;
        bool open = N.rf[i].uid != 0;
        EdLoad *l = N.rf[i].load;
        if (open && (!coder_doc(N.rf[i].uid, &d) || !d.doc)) bad = "was closed";
        else if (open && d.read_only) bad = "is read-only";
        else if (open && d.changes != N.rf[i].changes) bad = "changed";
        else if (!open && (!l || l->info.kind != ED_KIND_TEXT || !l->text)) bad = "can't be read as text";
        else if (!open && l->info.read_only) bad = "is read-only";
        if (bad) {
            snprintf(N.note, sizeof N.note, "Couldn't rename: \"%s\" %s.", N.rf[i].name, bad);
            rename_again();
            return;
        }
        add_row(i, -1, N.files[i].count, NULL);
        N.changes += N.files[i].count;
        if (open) N.open++; else N.closed++;
        const char *p = open ? NULL : l->text;
        int line = 0, last = -1, line_at;
        for (int k = 0; k < N.files[i].count && N.nrows < 5000; k++) {
            int want = N.files[i].edits[k].at.line, len = 0;
            const char *s = "";
            if (want == last) continue;
            last = want;
            line_at = k;
            if (open) { if (want < bare_doc_lines(d.doc)) s = bare_doc_line(d.doc, want, &len); }
            else {
                while (p && line < want) { p = strchr(p, '\n'); if (p) p++; line++; }
                if (p) { const char *e = strchr(p, '\n'); s = p; len = e ? (int)(e - p) : (int)strlen(p); }
            }
            for (int q = line_at; !open && q < N.files[i].count && N.files[i].edits[q].at.line == want; q++) {
                if (old_name_at(s, len, &N.files[i].edits[q])) continue;
                snprintf(N.note, sizeof N.note, "Couldn't rename: \"%s\" changed since the language server read it. Try again.", N.rf[i].name);
                rename_again();
                return;
            }
            add_row(i, want, 0, new_line(s, len, &N.files[i], k));
        }
    }
    N.state = REN_REVIEW;
    N.frames = 0;
}

void coder_rename_review(const char *to, EdLspFile *v, int n, bool utf8) {
    CoderServer s;
    (void)to;
    if (N.state != REN_WAIT) { edlsp_files_free(v, n); return; }
    coder_lsp_state(N.uid, &s);
    N.files = v;
    N.n = n;
    N.utf8 = utf8;
    N.rf = calloc((size_t)n, sizeof *N.rf);
    if (!N.rf) { rename_close(); return; }
    int closed = 0;
    for (int i = 0; i < n; i++) {
        CoderDoc d;
        if (!s.root || !edlsp_inside(v[i].path, s.root)) {
            coder_rename_failed("it changes files outside the folder that you trust");
            rename_again();
            return;
        }
        const wchar_t *rel = v[i].path + wcslen(s.root);       /* with its folder: names can be there two times */
        while (plat_is_sep(*rel)) rel++;
        u8_from_w(N.rf[i].name, sizeof N.rf[i].name, wcslen(rel) < sizeof N.rf[i].name / 3 ? rel : path_leaf(v[i].path), -1);
        if (coder_find(v[i].path, &d) && d.doc) {
            N.rf[i].uid = d.uid;
            N.rf[i].changes = d.changes;
            if (!coder_lsp_rename_knows(d.uid, v[i].version)) {
                char why[300];
                snprintf(why, sizeof why, "the language server doesn't have the changes in \"%s\". Save it first", N.rf[i].name);
                coder_rename_failed(why);
                rename_again();
                return;
            }
        } else closed++;
    }
    N.state = REN_READ;
    plat_atomic_set(&N.done, closed ? 0 : 1);
    if (closed && !(N.thread = plat_thread_start(read_main, NULL))) plat_atomic_set(&N.done, 1);
}

static void rename_apply(void) {
    for (int i = 0; i < N.n; i++) {
        CoderDoc d;
        if (N.rf[i].uid && (!coder_doc(N.rf[i].uid, &d) || d.changes != N.rf[i].changes)) {
            app_toast("The text changed after the review. Rename again.");
            rename_close();
            return;
        }
    }
    N.state = REN_WRITE;
    plat_atomic_set(&N.done, N.closed ? 0 : 1);
    if (N.closed && !(N.thread = plat_thread_start(write_main, NULL))) {
        for (int i = 0; i < N.n; i++) N.rf[i].failed = N.rf[i].load != NULL;
        plat_atomic_set(&N.done, 1);
    }
}

static void rename_finish(void) {
    int bad = 0;
    char first[200] = "", files[80];
    for (int i = 0; i < N.n; i++) {
        if (N.rf[i].uid) N.rf[i].failed = !coder_apply_edits(N.rf[i].uid, N.files[i].edits, N.files[i].count, N.utf8);
        else if (!N.rf[i].failed) coder_lsp_file_changed(N.files[i].path);
        if (N.rf[i].failed && !bad++) snprintf(first, sizeof first, "%s", N.rf[i].name);
    }
    snprintf(files, sizeof files, N.n - bad == 1 ? "%d file" : "%d files", N.n - bad);
    if (bad) app_toast("Renamed in %s. Couldn't change \"%s\"%s.", files, first, bad > 1 ? " and others" : "");
    else if (N.open) app_toast("Renamed in %s. Save all keeps the changes in the open documents.", files);
    else app_toast("Renamed in %s.", files);
    rename_close();
    coder_focus_text();
}

void coder_lists_frame(void) {
    if ((N.state != REN_READ && N.state != REN_WRITE) || !plat_atomic_get(&N.done)) return;
    if (N.thread) { plat_thread_join(N.thread, PLAT_FOREVER); plat_thread_free(N.thread); N.thread = NULL; }
    if (N.state == REN_READ) review_make();
    else rename_finish();
}

static void rename_sheet(bool top) {
    int pressed = top && coder_escape() && N.state != REN_WRITE ? 1 : 0;
    char title[480], text[300];
    N.frames++;
    if (N.state != REN_REVIEW && N.state != REN_WRITE) {
        bool wait = N.state != REN_FIELD;
        snprintf(title, sizeof title, "Rename \"%s\"", N.old);
        SHEET("rn_sheet", title, 440) {
            title_text(title);
            if (N.frames == 2 && !wait) {
                bare_focus(BARE_ID("rn_name"));
                bare_edit(BARE_ID("rn_name"), BARE_EDIT_SELECT_ALL);
            }
            BareTextStyle ts = { .font = BARE_MONO, .size = L.font, .color = L.text };
            BareState f = bare_input(N.to, sizeof N.to, .id = BARE_ID("rn_name"), .text_style = &ts, .width = BARE_GROW, .caret = L.accent,
                                     .label = "New name");
            if (f.submitted && top && !wait) pressed = 2;
            if (N.note[0]) body_text(N.note, L.font, L.text);
            bare_row(.width = BARE_GROW, .gap = 8, .justify = BARE_END) {
                if (ui_button(BARE_ID("rn_cancel"), 0, "Cancel", true, false).clicked) pressed = 1;
                if (ui_button(BARE_ID("rn_go"), 0, wait ? "Looking" ELL : "Review", !wait && N.to[0] && strcmp(N.to, N.old), true).clicked) pressed = 2;
            }
        }
        if (pressed == 2 && N.to[0] && strcmp(N.to, N.old) != 0) {
            N.note[0] = 0;
            N.state = REN_WAIT;
            if (!coder_lsp_rename(N.uid, N.at, N.to)) coder_rename_failed("the language server isn't ready");
        }
    } else {
        snprintf(title, sizeof title, "Rename \"%s\" to \"%s\"?", N.old, N.to);
        char files[40], places[40];
        snprintf(files, sizeof files, N.n == 1 ? "%d file" : "%d files", N.n);
        snprintf(places, sizeof places, N.changes == 1 ? "%d place" : "%d places", N.changes);
        int k = snprintf(text, sizeof text, "%s in %s.", places, files);
        if (N.closed) snprintf(text + k, sizeof text - (size_t)k, N.closed == 1 ? " %d of them isn't open: it changes on the disk at once, and Undo can't bring it back."
                               : " %d of them aren't open: they change on the disk at once, and Undo can't bring them back.", N.closed);
        float h = (float)N.nrows * ROW_H + 8, most = app.win.y - 300;
        if (most > 380) most = 380;
        if (h > most) h = most;
        SHEET("rn_review", title, app.win.x - 80 < 700 ? app.win.x - 80 : 700) {
            title_text(title);
            body_text(text, L.font, L.text);
            bare_column(.id = BARE_ID("rn_list"), .width = BARE_GROW, .height = h, .scroll = BARE_SCROLL_Y, .radius = L.liquid ? 10.0f : 2.0f,
                        .border = 1, .border_color = L.hairline, .pad = { 4, 4, 4, 4 }, .a11y = { .role = BARE_ROLE_LIST, .label = "Changes" }) {
                bare_visible(i, N.nrows, ROW_H) {
                    const RRow *r = &N.rows[i];
                    char s[400], label[460];
                    if (r->line < 0) snprintf(s, sizeof s, r->count == 1 ? "%s  \xC2\xB7  %d change%s" : "%s  \xC2\xB7  %d changes%s", N.rf[r->file].name, r->count,
                                              N.rf[r->file].uid ? "" : ", on the disk");
                    else snprintf(s, sizeof s, "%s", r->text ? r->text : "");
                    snprintf(label, sizeof label, r->line < 0 ? "%.0d%s" : "Line %d: %s", r->line < 0 ? 0 : r->line + 1, s);
                    bare_row(.width = BARE_GROW, .height = ROW_H, .gap = 10, .align = BARE_CENTER, .pad = { 0, 10, 0, r->line < 0 ? 8.0f : 22.0f },
                             .a11y = { .role = BARE_ROLE_LIST_ITEM, .label = label, .index = i + 1, .count = N.nrows }) {
                        if (r->line >= 0) {
                            char num[16];
                            snprintf(num, sizeof num, "%d", r->line + 1);
                            bare_row(.width = 44) { bare_text(num, .font = BARE_MONO, .size = 11.5f, .color = L.faint, .nowrap = true); }
                        }
                        bare_row(.width = BARE_GROW, .clip = true) {
                            bare_text(s, .font = r->line < 0 ? app.font : BARE_MONO, .size = 12, .weight = r->line < 0 ? BARE_SEMIBOLD : BARE_REGULAR,
                                      .color = L.text, .nowrap = true, .ellipsis = true);
                        }
                    }
                }
            }
            bare_row(.width = BARE_GROW, .gap = 8, .justify = BARE_END) {
                bool idle = N.state == REN_REVIEW;
                if (ui_button(BARE_ID("rn_no"), 0, "Cancel", idle, false).clicked) pressed = 1;
                if (ui_button(BARE_ID("rn_yes"), 0, "Rename", idle, true).clicked && idle) pressed = 3;
            }
        }
        if (N.frames == 2) bare_focus(BARE_ID("rn_no"));
        if (pressed == 3) { rename_apply(); return; }
    }
    if (pressed == 1) { rename_close(); coder_focus_text(); }
}

/* ---- all of it --------------------------------------------------------------------------------------------------- */

bool coder_lists_sheet_open(void) { return T.uid || N.state; }
void coder_lists_sheet(bool top) {
    if (N.state) rename_sheet(top && !T.uid);
    if (T.uid) trust_sheet(top);
}
void coder_lists_quit(void) {
    if (N.state) rename_close();
    places_free();
    memset(&G, 0, sizeof G);
    memset(&H, 0, sizeof H);
    memset(&T, 0, sizeof T);
}
