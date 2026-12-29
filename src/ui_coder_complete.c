/* ui_coder_complete.c: the completion list at the caret (docs/notes/code-editor.md, "Completion").
 *
 * The entries come from three places: the words of the open documents, the symbols of the document, and the language
 * server when one runs (ui_coder_lsp.c). The words show at once; the answer of the server comes into the same list
 * later. The text area keeps the focus: Bare gives each key to complete_key first (BareEditor.key). */
#include "ui_coder.h"
#include "ui_commands.h"
#include "db.h"
#include "ed/edwords.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define ROWS 8                          /* rows on the screen */
#define ROW_H 24.0f
#define ITEMS 200
#define SCAN_BYTES (1u << 20)           /* the text that one opening reads from the document, and from all others */
#define SYMS 2000

typedef struct Item {
    char *label, *detail, *insert;      /* insert NULL: the label */
    int score;
    int server;                         /* the index of the server's entry + 1 (0: a word) */
} Item;

static struct {
    bool on;                            /* coder.complete: the list opens by itself */
    bool open;
    bool manual;                        /* Ctrl+Space opened it */
    uint32_t uid;
    uint32_t changes;                   /* the document when the list was made */
    int line, start;                    /* the place of the word that the user types */
    char typed[128];
    EdWords *words;
    Item items[ITEMS];
    int count, hot, top;
    uint32_t seen_uid, seen_changes;    /* the last state of the document, to know what the last frame changed */
    BareTextPos seen_caret;
    bool want;                          /* Ctrl+Space */
    bool moved;                         /* the user went to a row with the arrows */
} C;

static void items_clear(void) {
    for (int i = 0; i < C.count; i++) { free(C.items[i].label); free(C.items[i].detail); free(C.items[i].insert); }
    memset(C.items, 0, sizeof C.items);
    C.count = 0;
}

void coder_complete_close(void) {
    if (C.open) coder_lsp_complete_stop();
    C.open = C.moved = false;
    items_clear();
    if (C.words) edwords_clear(C.words);
}

void coder_complete_init(void) { C.on = db_get_bool("coder.complete", true); }
bool coder_complete_on(void) { return C.on; }
void coder_complete_set(bool on) {
    C.on = on;
    db_set_bool("coder.complete", on);
    if (!on) coder_complete_close();
}

void coder_complete_quit(void) {
    coder_complete_close();
    edwords_free(C.words);
    C.words = NULL;
}

static void item_add(const char *label, const char *detail, const char *insert, int score, int server) {
    for (int i = 0; i < C.count; i++) {
        if (strcmp(C.items[i].label, label) != 0) continue;
        if (!server || (C.items[i].server && strcmp(C.items[i].detail ? C.items[i].detail : "", detail ? detail : ""))) {
            if (!server) return;        /* the server's entry stays */
            continue;                   /* two entries of the server with one name, such as overloads */
        }
        free(C.items[i].detail);
        free(C.items[i].insert);
        C.items[i].detail = detail && detail[0] ? _strdup(detail) : NULL;
        C.items[i].insert = insert ? _strdup(insert) : NULL;
        C.items[i].server = server;
        if (score > C.items[i].score) C.items[i].score = score;
        return;
    }
    Item n = { _strdup(label), detail && detail[0] ? _strdup(detail) : NULL, insert ? _strdup(insert) : NULL, score, server };
    if (!n.label) { free(n.detail); free(n.insert); return; }
    if (C.count == ITEMS) {             /* full: the worst goes */
        int low = 0;
        for (int i = 1; i < C.count; i++) if (C.items[i].score < C.items[low].score) low = i;
        if (C.items[low].score >= score) { free(n.label); free(n.detail); free(n.insert); return; }
        free(C.items[low].label);
        free(C.items[low].detail);
        free(C.items[low].insert);
        C.items[low] = n;
        return;
    }
    C.items[C.count++] = n;
}

static int by_score(const void *a, const void *b) {
    const Item *x = a, *y = b;
    if (x->score != y->score) return y->score - x->score;
    int c = _stricmp(x->label, y->label);
    return c ? c : strcmp(x->label, y->label);
}

/* The list for the typed letters. The words are there already. */
static void rank(void) {
    char keep[160] = "";
    if (C.moved && C.hot < C.count) snprintf(keep, sizeof keep, "%s", C.items[C.hot].label);   /* what the user went to */
    items_clear();
    CoderCompletion s;
    int n = coder_lsp_complete_items(C.uid, NULL, 0);
    for (int i = 0; i < n; i++) {
        if (!coder_lsp_complete_items(C.uid, &s, i)) break;
        int score = edwords_score(s.filter, C.typed);
        if (score) item_add(s.label, s.detail, s.insert, score + 60 + s.order, i + 1);
    }
    static EdWordHit hits[ITEMS];
    int k = edwords_match(C.words, C.typed, hits, n ? 40 : ITEMS);
    for (int i = 0; i < k; i++) item_add(hits[i].word, hits[i].kind, NULL, hits[i].score, 0);
    qsort(C.items, (size_t)C.count, sizeof C.items[0], by_score);
    C.hot = C.top = 0;
    C.moved = false;
    for (int i = 0; i < C.count && keep[0]; i++) if (!strcmp(C.items[i].label, keep)) { C.hot = i; C.moved = true; }
    if (C.hot >= ROWS) C.top = C.hot - ROWS + 1;
}

static void collect(const CoderDoc *d, BareTextPos at) {
    if (!C.words) C.words = edwords_new();
    if (!C.words) return;
    edwords_clear(C.words);
    edwords_add(C.words, &d->text, at.line, at.line, at.col, SCAN_BYTES, 0);
    if (d->syn) {
        static EdSymbol *sym;
        if (!sym) sym = malloc(sizeof *sym * SYMS);
        /* the symbols of a large document take too long for a key press: the words have their names */
        int n = sym && bare_doc_lines(d->doc) < 5000 ? edsyntax_symbols(d->syn, &d->text, sym, SYMS) : 0;
        for (int i = 0; i < n; i++) {
            int len = (int)strlen(sym[i].name), a = 0;
            while (a < len && edwords_byte((unsigned char)sym[i].name[a])) a++;
            if (a == len && !(sym[i].line == at.line && at.col >= sym[i].col && at.col <= sym[i].col + len))
                edwords_put(C.words, sym[i].name, len, sym[i].kind, 0);
        }
    }
    size_t left = SCAN_BYTES;
    for (int i = 0, k = 1; i < coder_count() && left > 0 && k < 20; i++) {
        CoderDoc o;
        if (!coder_at(i, &o) || !o.doc || o.uid == d->uid || o.compare) continue;
        size_t used = edwords_add(C.words, &o.text, bare_doc_caret(o.doc).line, -1, 0, left, k++);
        left = used < left ? left - used : 0;
    }
}

/* True when the place is in a comment or a string, where the list does not open by itself. */
static bool in_prose(const CoderDoc *d, BareTextPos at) {
    if (!d->syn) return false;
    EdSpan sp[128];
    int n = edsyntax_spans(d->syn, &d->text, at.line, sp, 128);
    for (int i = 0; i < n; i++)
        if (at.col > sp[i].start && at.col <= sp[i].end) return sp[i].tok == ED_TOK_COMMENT || sp[i].tok == ED_TOK_STRING;
    return false;
}

static void open_at(const CoderDoc *d, BareTextPos at, int start, bool manual) {
    int n;
    const char *s = bare_doc_line(d->doc, at.line, &n);
    if (at.col - start >= (int)sizeof C.typed) { coder_complete_close(); return; }
    bool fresh = !C.open || C.uid != d->uid || C.line != at.line || C.start != start;
    memcpy(C.typed, s + start, (size_t)(at.col - start));
    C.typed[at.col - start] = 0;
    if (fresh) {
        coder_complete_close();
        C.uid = d->uid;
        C.line = at.line;
        C.start = start;
        C.manual = manual;
        collect(d, at);
        coder_lsp_complete_ask(d->uid, at, start);
    } else if (coder_lsp_complete_again(d->uid)) {
        coder_lsp_complete_ask(d->uid, at, start);
    }
    C.open = true;
    C.changes = d->changes;
    rank();
}

/* After the text area of the document ran: what the user did opens, updates or closes the list. */
void coder_complete_after(uint32_t uid) {
    CoderDoc d;
    if (!coder_doc(uid, &d) || !d.doc) return;
    BareTextPos at = bare_doc_caret(d.doc), was = C.seen_caret;
    bool same = C.seen_uid == uid, typed = same && C.seen_changes != d.changes;
    bool moved = !same || at.line != was.line || at.col != was.col;
    C.seen_uid = uid;
    C.seen_changes = d.changes;
    C.seen_caret = at;
    bool want = C.want;
    C.want = false;
    int len, selected = 0;
    bare_doc_selected(d.doc, &selected);
    const char *s = bare_doc_line(d.doc, at.line, &len);
    int start = edwords_start(s, at.col);
    bool usable = !d.read_only && bare_doc_selections(d.doc) == 1 && !selected;
    if (want) {
        if (usable) { coder_complete_close(); open_at(&d, at, start, true); }
        return;
    }
    if (C.open && C.uid != uid) { coder_complete_close(); return; }
    if (typed && usable) {
        bool forward = at.line == was.line && at.col > was.col && at.col - was.col <= 4;   /* a letter, not a paste */
        if (C.open) {
            if (at.line != C.line || start != C.start || (at.col == C.start && !C.manual)) coder_complete_close();
            else open_at(&d, at, start, C.manual);
        }
        if (!C.open && forward && C.on) {
            bool letters = at.col - start >= 2 && !(s[start] >= '0' && s[start] <= '9');
            char trigger = at.col > 0 ? s[at.col - 1] : 0;
            bool asked = coder_lsp_trigger(uid, trigger);
            if ((letters || asked) && (d.lang || asked) && !(d.lang && !strcmp(edlang_name(d.lang), "Markdown")) && !in_prose(&d, at))
                open_at(&d, at, start, false);
        }
    } else if (C.open && (moved || !usable)) {
        coder_complete_close();
    }
}

/* The server's answer is here. */
void coder_complete_refresh(uint32_t uid) {
    if (C.open && C.uid == uid) { rank(); bare_wake(); }
}

static void accept(int i) {
    CoderDoc d;
    if (i < 0 || i >= C.count || !coder_doc(C.uid, &d) || !d.doc) { coder_complete_close(); return; }
    BareTextPos at = bare_doc_caret(d.doc);
    Item *it = &C.items[i];
    const char *text = it->insert ? it->insert : it->label;
    if (!it->server || !coder_lsp_complete_apply(C.uid, it->server - 1, (BareTextPos){ C.line, C.start }, at)) {
        bare_doc_select(d.doc, (BareTextPos){ C.line, C.start }, at);
        bare_doc_insert(d.doc, text);
    }
    coder_complete_close();
    if (coder_doc(C.uid, &d) && d.doc) {   /* the change of the accept opens no new list */
        C.seen_changes = d.changes;
        C.seen_caret = bare_doc_caret(d.doc);
    }
}

bool coder_complete_key(int key, int mods) {
    if (!C.open || !C.count) {
        if (C.open && key == BARE_KEY_ESCAPE) { coder_complete_close(); return true; }
        return false;
    }
    if (mods & (BARE_MOD_CTRL | BARE_MOD_ALT | BARE_MOD_SUPER)) return false;
    int to = C.hot;
    switch (key) {
    case BARE_KEY_ESCAPE: coder_complete_close(); return true;
    case BARE_KEY_DOWN: to = (C.hot + 1) % C.count; break;
    case BARE_KEY_UP: to = (C.hot + C.count - 1) % C.count; break;
    case BARE_KEY_PAGE_DOWN: to = C.hot + ROWS < C.count ? C.hot + ROWS : C.count - 1; break;
    case BARE_KEY_PAGE_UP: to = C.hot > ROWS ? C.hot - ROWS : 0; break;
    case BARE_KEY_ENTER: case BARE_KEY_TAB:
        if (mods & BARE_MOD_SHIFT) return false;
        /* Enter is a new line first: it takes a row only after the arrows or Ctrl+Space, or for an entry of the
         * server that is not the word itself. Tab always takes the row. */
        if (key == BARE_KEY_ENTER && !C.manual && !C.moved &&
            (!C.items[C.hot].server || !strcmp(C.items[C.hot].label, C.typed))) {
            coder_complete_close();
            return false;
        }
        accept(C.hot);
        return true;
    default: return false;
    }
    C.hot = to;
    C.moved = true;
    if (C.hot < C.top) C.top = C.hot;
    if (C.hot >= C.top + ROWS) C.top = C.hot - ROWS + 1;
    bare_announce(C.items[C.hot].label, false);
    return true;
}

void coder_complete_want(void) { C.want = true; bare_wake(); }
bool coder_complete_shown(void) { return C.open && C.count > 0; }

/* The list, over the whole window (ui_coder_sheet). */
void coder_complete_draw(void) {
    CoderDoc d;
    if (!C.open) return;
    if (!coder_visible(&d) || d.uid != C.uid || !d.doc || !bare_editor_focused(d.doc)) { coder_complete_close(); return; }
    if (!C.count) return;
    BareRect at;
    if (!bare_editor_caret(d.doc, &at)) return;
    int rows = C.count < ROWS ? C.count : ROWS;
    float w = 340, h = (float)rows * ROW_H + 10;
    float x = at.x - bare_text_width(C.typed, &(BareTextStyle){ .font = BARE_MONO, .size = d.preview ? 12.0f : 13.0f }) - 14, y = at.y + at.h + 3;
    if (x + w > app.win.x - 8) x = app.win.x - 8 - w;
    if (x < 8) x = 8;
    if (y + h > app.win.y - 8) y = at.y - h - 3;
    int pick = -1;
    bare_column(.id = BARE_ID("cc_list"), .position = BARE_ABSOLUTE, .x = x, .y = y, .width = w, .height = h, .padding = 5,
                .radius = L.liquid ? 10.0f : 6.0f, .color = L.bar.a ? (BareColor){ L.bar.r, L.bar.g, L.bar.b, 255 } : L.panel,
                .border = 1, .border_color = L.edge, .shadow = L.float_shadow, .clip = true,
                .a11y = { .role = BARE_ROLE_LIST, .label = "Completions" }) {
        BareState st = bare_this();
        if (st.hovered) {
            int by = (int)(-bare_wheel().y * 3);
            if (by) {
                C.top += by;
                if (C.top > C.count - rows) C.top = C.count - rows;
                if (C.top < 0) C.top = 0;
            }
        }
        for (int i = C.top; i < C.top + rows && i < C.count; i++) {
            const Item *it = &C.items[i];
            bool hot = i == C.hot;
            bare_row(.id = BARE_IDI("cc_row", (uint32_t)(i - C.top)), .width = BARE_GROW, .height = ROW_H, .pad = { 0, 8, 0, 8 },
                     .gap = 10, .align = BARE_CENTER, .radius = L.liquid ? 6.0f : 4.0f,
                     .color = hot ? L.accent_soft : BARE_CLEAR, .hover = { .color = hot ? L.accent_soft : L.hover },
                     .a11y = { .role = BARE_ROLE_LIST_ITEM, .label = it->label, .value = it->detail, .selected = hot,
                               .index = i + 1, .count = C.count }) {
                if (bare_this().clicked) pick = i;
                bare_row(.width = BARE_GROW, .clip = true) {
                    bare_text(it->label, .font = BARE_MONO, .size = 12.5f, .color = L.text, .nowrap = true, .ellipsis = true);
                }
                if (it->detail) {
                    bare_row(.max_width = 150, .clip = true) {
                        bare_text(it->detail, .font = app.font, .size = 11, .color = L.faint, .nowrap = true, .ellipsis = true);
                    }
                }
            }
        }
    }
    if (pick >= 0) { accept(pick); coder_focus_text(); }
}
