/* ui_coder.c: the code editor (docs/plans/m10-code-editor.md, sections 2.7 to 2.9).
 *
 * This file owns the open documents. Each document (EdDoc) has its path, its BareDoc, the data of the file on disk
 * (EdFileInfo), its syntax (EdSyntax) and its load ticket. The editor core in src/ed/ reads and writes the files;
 * this file only draws and asks.
 *
 * Two places show a document:
 *  - The preview pane: the file that has the focus in the file list. The load starts 120 ms after the focus stops.
 *    A preview document without changes is freed when the focus moves. A preview document with changes moves into
 *    the workspace, and a toast says so. It is never dropped and never saved automatically.
 *  - The workspace (the Editor tab): a flag, not a Tab. When it is shown, ui_main draws it in place of the folder,
 *    and the preview pane draws nothing. active_tab() stays the folder tab below it.
 *
 * Three guards keep changes that are not saved: the close of a document, the close of the window (main.c turns the
 * close guard of Bare on), and the focus that leaves the preview. Every save goes through edfile_save_lines. */
#include "app.h"
#include "ui_commands.h"
#include "db.h"
#include "ed/edfile.h"
#include "ed/edsearch.h"
#include "ed/edsyntax.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define IC_SAVE 0xE74E
#define PREVIEW_DELAY 0.12          /* seconds after the focus stops on a file */
#define PREVIEW_W 300.0f            /* the width of the preview pane (ui_panels.c) */

typedef struct EdDoc {
    uint32_t uid;
    wchar_t *path;                  /* the full path (heap) */
    char name[NAME_MAX_U8];         /* the file name, UTF-8 */
    char label[NAME_MAX_U8 + 16];   /* the name of the text area for screen readers */
    char comment[16];               /* the line comment and a space ("// "), or "" */
    uint32_t load_flags;            /* ED_LOAD_COPY: a copy from an archive */
    uint64_t ticket;                /* a load in work (0: none) */
    bool loaded;                    /* the loader gave its result */
    PlatErr err;                    /* ED_KIND_ERROR: why the read failed */
    EdFileInfo info;
    BareDoc *doc;                   /* ED_KIND_TEXT only */
    EdText text;
    EdSyntax *syn;
    const EdLang *lang;
    EdIndent indent;
    bool go;                        /* select go_line, go_col and go_len when the text is there */
    int go_line, go_col, go_len;
    bool hex_on;                    /* the workspace shows the hex view of the file */
    bool hex_tried;                 /* a file with a very long line opened the hex view by itself one time */
    UiHex *hex;
} EdDoc;

/* The workspace. */
static struct {
    EdLoader *loader;
    EdDoc **docs;
    int count, cap, active;
    bool shown;
    bool focus_next;                /* give the focus to the editor when it is drawn */
    bool had_focus;                 /* the workspace editor had the focus in the last frame */
    bool wrap, minimap;             /* coder.wrap, coder.minimap */
    uint32_t next_uid;
    bool arrows;                    /* Up and Down are bound for the editor now */
} W;

/* The preview. */
static struct {
    wchar_t path[ADDR_MAX];         /* the candidate file ("" none) */
    char name[NAME_MAX_U8];
    uint64_t size, mtime;
    uint32_t flags;                 /* ED_LOAD_* */
    double since;                   /* when the focus stopped on it */
    bool unknown;                   /* its extension is not a known text type: only text shows the editor */
    bool dropped;                   /* show the classic preview until the focus moves */
    EdDoc *doc;
    bool owned;                     /* doc is the preview's own (else a workspace document) */
    bool drawn;                     /* the preview editor was drawn in the last frame */
} P;

/* The sheets. */
enum { SHEET_NONE, SHEET_DOC, SHEET_WINDOW, SHEET_CHANGED };
enum { THEN_NONE, THEN_CLOSE, THEN_WINDOW };
static struct {
    int kind;
    uint32_t doc;                   /* SHEET_DOC and SHEET_CHANGED */
    int then;                       /* SHEET_CHANGED: what continues after Overwrite */
} S;

/* The find bar's regular expressions (one EdRegex, on the UI thread). */
static struct {
    char query[512];
    int flags;
    EdRegex *re;
    bool tried;                     /* query and flags were compiled */
    char err[320];
    bool slow, told;
} F;

/* Go to symbol: a picker in the style of the command palette (ui_palette.c). */
#define SYM_MAX  4096
#define SYM_ROW  36.0f
#define SYM_ROWS 9
typedef struct SymHit { int sym, score; } SymHit;
static struct {
    bool open;
    uint32_t doc;
    EdSymbol *all;                  /* the symbols of the document, when the picker opened */
    int count;
    SymHit *hits;                   /* the symbols that match the filter, best first */
    int nhits;
    char text[128], seen[128];
    int hot;
    bool follow;                    /* scroll the hot row into the view */
    uint32_t seq;
    int frames;                     /* frames since it opened */
} Y;

/* Escape: Bare uses the first Escape to remove the focus from a control, so bare_key_pressed does not always see
 * it. The edge of the key does. */
static bool esc_now, esc_prev;

static const char *const NO_DOC = "Open a file in the editor first.";

/* ---- documents ------------------------------------------------------------------------------------------------- */

static int text_count(void *user) { return bare_doc_lines(((EdDoc *)user)->doc); }
static const char *text_line(void *user, int line, int *len) { return bare_doc_line(((EdDoc *)user)->doc, line, len); }

static bool modified(const EdDoc *d) { return d && d->doc && bare_doc_modified(d->doc); }
static bool has_text(const EdDoc *d) { return d && d->loaded && d->doc && d->info.kind == ED_KIND_TEXT; }

static void wake(void *user) { (void)user; bare_wake(); }

static void request(EdDoc *d) {
    wchar_t api[ADDR_MAX];
    path_for_api(api, ADDR_MAX, d->path);
    d->ticket = W.loader ? edload_request(W.loader, api, d->load_flags) : 0;
    if (!d->ticket) {
        d->loaded = true;
        d->info.kind = ED_KIND_ERROR;
        d->err = PLAT_ERR_NOT_ENOUGH_MEMORY;
    }
}

static EdDoc *doc_new(const wchar_t *path, const char *name, uint32_t flags) {
    EdDoc *d = calloc(1, sizeof *d);
    if (!d) return NULL;
    d->path = w_dup(path);
    if (!d->path) { free(d); return NULL; }
    d->uid = ++W.next_uid;
    if (name && name[0]) snprintf(d->name, sizeof d->name, "%s", name);
    else u8_from_w(d->name, sizeof d->name, path_leaf(path), -1);
    snprintf(d->label, sizeof d->label, "Text of \"%s\"", d->name);
    d->load_flags = flags;
    d->text = (EdText){ d, text_count, text_line };
    d->indent = (EdIndent){ false, 4 };
    request(d);
    return d;
}

static void doc_free(EdDoc *d) {
    if (!d) return;
    if (d->ticket && W.loader) edload_cancel(W.loader, d->ticket);
    if (d->doc) {
        bare_doc_watch(d->doc, NULL, NULL);
        bare_doc_free(d->doc);
    }
    edsyntax_free(d->syn);
    ui_hex_free(d->hex);
    free(d->path);
    free(d);
}

/* Reads the file again (a document without changes, after a folder replace changed the file). */
static void reload(EdDoc *d) {
    if (d->ticket && W.loader) edload_cancel(W.loader, d->ticket);
    d->ticket = 0;
    if (d->doc) {
        bare_doc_watch(d->doc, NULL, NULL);
        bare_doc_free(d->doc);
        d->doc = NULL;
    }
    edsyntax_free(d->syn);
    d->syn = NULL;
    d->lang = NULL;
    d->comment[0] = 0;
    ui_hex_free(d->hex);   /* the hex view opens again with the new size */
    d->hex = NULL;
    d->loaded = false;
    memset(&d->info, 0, sizeof d->info);
    d->err = PLAT_ERR_SUCCESS;
    request(d);
}

/* Bare tells each change of the text: the parse follows it. */
static void on_change(void *user, const BareDocChange *c) {
    EdDoc *d = user;
    if (!d->syn) return;
    if (c->reset) edsyntax_reset(d->syn);
    else edsyntax_edit(d->syn, &d->text, c->start.line, c->start.col, c->old_end.line, c->old_end.col,
                       c->new_end.line, c->new_end.col, c->old_bytes, c->new_bytes);
}

/* A load result becomes the document. */
static void adopt(EdDoc *d, EdLoad *r) {
    d->loaded = true;
    d->info = r->info;
    d->err = r->err;
    if (r->info.kind != ED_KIND_TEXT || !r->text) return;
    if (r->len > (size_t)ED_TEXT_MAX) { d->info.kind = ED_KIND_TOO_LARGE; return; }
    d->doc = bare_doc_create();
    if (!d->doc) { d->info.kind = ED_KIND_ERROR; d->err = PLAT_ERR_NOT_ENOUGH_MEMORY; return; }
    bare_doc_set_text(d->doc, r->text, (int)r->len);
    int n = 0;
    const char *first = bare_doc_lines(d->doc) ? bare_doc_line(d->doc, 0, &n) : "";
    char line0[256];
    if (n > (int)sizeof line0 - 1) n = (int)sizeof line0 - 1;
    memcpy(line0, first, (size_t)n);
    line0[n] = 0;
    d->lang = edlang_for(d->name, line0);
    d->syn = edsyntax_new(d->lang);
    const char *c = edlang_comment(d->lang);
    if (c) snprintf(d->comment, sizeof d->comment, "%s ", c);
    bare_doc_watch(d->doc, on_change, d);
    d->indent = ed_detect_indent(&d->text);
    if (d->indent.width < 1) d->indent.width = 4;
}

static bool take(EdDoc *d) {
    if (!d || !d->ticket || !W.loader) return false;
    EdLoad *r = edload_take(W.loader, d->ticket);
    if (!r) return false;
    d->ticket = 0;
    adopt(d, r);
    edload_free(r);
    return true;
}

static bool has_identity(const EdFileInfo *i) {
    if (i->kind == ED_KIND_ERROR) return false;
    for (int k = 0; k < 16; k++) if (i->disk.id[k]) return true;
    return false;
}

/* The same file: the identity first, then the path. */
static bool same_file(const EdDoc *a, const EdDoc *b) {
    if (a->loaded && b->loaded && has_identity(&a->info) && has_identity(&b->info))
        return plat_same_file(&a->info.disk, &b->info.disk);
    return _wcsicmp(a->path, b->path) == 0;
}

static int doc_index(const EdDoc *d) {
    for (int i = 0; i < W.count; i++) if (W.docs[i] == d) return i;
    return -1;
}

static int find_path(const wchar_t *path) {
    for (int i = 0; i < W.count; i++) if (!_wcsicmp(W.docs[i]->path, path)) return i;
    return -1;
}

static EdDoc *by_uid(uint32_t uid) {
    for (int i = 0; i < W.count; i++) if (W.docs[i]->uid == uid) return W.docs[i];
    if (P.doc && P.doc->uid == uid) return P.doc;
    return NULL;
}

static bool docs_add(EdDoc *d) {
    if (W.count == W.cap) {
        int cap = W.cap ? W.cap * 2 : ED_DOCS_MAX;
        EdDoc **n = realloc(W.docs, sizeof *n * (size_t)cap);
        if (!n) return false;
        W.docs = n;
        W.cap = cap;
    }
    W.docs[W.count] = d;
    W.active = W.count++;
    return true;
}

/* Removes the document and frees it. Its changes are gone: the caller asked first. */
static void close_doc(EdDoc *d) {
    int i = doc_index(d);
    if (i >= 0) {
        memmove(W.docs + i, W.docs + i + 1, sizeof *W.docs * (size_t)(W.count - i - 1));
        W.count--;
        if (W.active > i) W.active--;
        if (W.active >= W.count) W.active = W.count - 1;
        if (W.active < 0) W.active = 0;
    }
    if (P.doc == d) {   /* the classic preview until the focus moves */
        P.doc = NULL;
        P.owned = false;
        P.dropped = true;
    }
    doc_free(d);
}

static EdDoc *active_doc(void) { return W.count ? W.docs[W.active] : NULL; }

/* The document that the commands act on: the workspace's, or else the preview's. */
static EdDoc *current(void) {
    if (W.shown) return active_doc();
    if (P.doc) return P.doc;
    return active_doc();
}

static BareId editor_id(const EdDoc *d) {
    return d == P.doc && !W.shown ? BARE_ID("coder_pv") : BARE_IDI("coder_ed", d->uid);
}

/* The preview's own document goes into the workspace (the Editor tab shows it). */
static void preview_to_workspace(bool toast) {
    if (!P.doc || !P.owned) return;
    if (!docs_add(P.doc)) return;   /* no memory: it stays the preview's, so nothing is lost */
    P.owned = false;
    if (toast) app_toast("\"%s\" has changes that are not saved. It stays open in the editor.", P.doc->name);
}

/* The focus left the file of the preview. */
static void preview_leave(void) {
    if (P.doc && P.owned) {
        if (modified(P.doc)) preview_to_workspace(true);
        if (P.owned) {
            if (modified(P.doc)) return;   /* it could not move: keep it, never drop changes */
            doc_free(P.doc);
        }
    }
    P.doc = NULL;
    P.owned = false;
}

/* ---- settings and colours -------------------------------------------------------------------------------------- */

static BareColor alpha_of(BareColor c, int a) { c.a = (uint8_t)a; return c; }

/* The surface of the editor: opaque, so that the syntax colours keep their contrast also in Liquid. */
static BareColor surface(void) {
    if (app.high_contrast || !L.liquid) return L.field;
    return L.dark ? BARE_RGB(26, 28, 38) : BARE_RGB(250, 250, 252);
}

/* Syntax colours. Each has a contrast of 4.5:1 or more on the surfaces above (dark: on 55,55,55 and 26,28,38;
 * light: on white and 250,250,252). Style bits: 1 bold, 2 italic, 4 underline. */
typedef struct TokLook { uint8_t r, g, b, a, style; } TokLook;
static const TokLook dark_looks[ED_TOK_COUNT] = {
    [ED_TOK_PLAIN] = { 0, 0, 0, 0, 0 },
    [ED_TOK_KEYWORD] = { 110, 180, 255, 255, 0 },
    [ED_TOK_STRING] = { 232, 165, 120, 255, 0 },
    [ED_TOK_COMMENT] = { 140, 195, 120, 255, 2 },
    [ED_TOK_NUMBER] = { 181, 225, 160, 255, 0 },
    [ED_TOK_TYPE] = { 80, 210, 190, 255, 0 },
    [ED_TOK_FUNCTION] = { 230, 222, 150, 255, 0 },
    [ED_TOK_CONSTANT] = { 120, 200, 255, 255, 0 },
    [ED_TOK_PROPERTY] = { 160, 210, 250, 255, 0 },
    [ED_TOK_OPERATOR] = { 215, 215, 215, 255, 0 },
    [ED_TOK_PUNCTUATION] = { 200, 200, 200, 255, 0 },
    [ED_TOK_TAG] = { 110, 180, 255, 255, 0 },
    [ED_TOK_ATTRIBUTE] = { 160, 210, 250, 255, 0 },
    [ED_TOK_ESCAPE] = { 230, 200, 110, 255, 0 },
    [ED_TOK_VARIABLE_BUILTIN] = { 110, 180, 255, 255, 0 },
    [ED_TOK_HEADING] = { 110, 180, 255, 255, 1 },
    [ED_TOK_EMPHASIS] = { 0, 0, 0, 0, 2 },
    [ED_TOK_STRONG] = { 0, 0, 0, 0, 1 },
    [ED_TOK_LINK] = { 120, 200, 255, 255, 4 },
    [ED_TOK_RAW] = { 232, 165, 120, 255, 0 },
};
static const TokLook light_looks[ED_TOK_COUNT] = {
    [ED_TOK_PLAIN] = { 0, 0, 0, 0, 0 },
    [ED_TOK_KEYWORD] = { 0, 60, 190, 255, 0 },
    [ED_TOK_STRING] = { 163, 21, 21, 255, 0 },
    [ED_TOK_COMMENT] = { 0, 110, 0, 255, 2 },
    [ED_TOK_NUMBER] = { 9, 110, 80, 255, 0 },
    [ED_TOK_TYPE] = { 20, 110, 130, 255, 0 },
    [ED_TOK_FUNCTION] = { 121, 80, 0, 255, 0 },
    [ED_TOK_CONSTANT] = { 0, 80, 160, 255, 0 },
    [ED_TOK_PROPERTY] = { 0, 70, 140, 255, 0 },
    [ED_TOK_OPERATOR] = { 60, 60, 60, 255, 0 },
    [ED_TOK_PUNCTUATION] = { 70, 70, 70, 255, 0 },
    [ED_TOK_TAG] = { 128, 0, 0, 255, 0 },
    [ED_TOK_ATTRIBUTE] = { 160, 40, 40, 255, 0 },
    [ED_TOK_ESCAPE] = { 150, 70, 0, 255, 0 },
    [ED_TOK_VARIABLE_BUILTIN] = { 0, 60, 190, 255, 0 },
    [ED_TOK_HEADING] = { 0, 60, 190, 255, 1 },
    [ED_TOK_EMPHASIS] = { 0, 0, 0, 0, 2 },
    [ED_TOK_STRONG] = { 0, 0, 0, 0, 1 },
    [ED_TOK_LINK] = { 0, 90, 180, 255, 4 },
    [ED_TOK_RAW] = { 163, 21, 21, 255, 0 },
};

static TokLook tok_look(int tok) {
    if (tok <= ED_TOK_PLAIN || tok >= ED_TOK_COUNT) return (TokLook){ 0 };
    if (app.high_contrast) {   /* the text colour for all tokens: bold keywords and headings, italic comments */
        TokLook t = { 0 };
        if (tok == ED_TOK_KEYWORD || tok == ED_TOK_HEADING || tok == ED_TOK_STRONG) t.style = 1;
        else if (tok == ED_TOK_COMMENT || tok == ED_TOK_EMPHASIS) t.style = 2;
        else if (tok == ED_TOK_LINK) t.style = 4;
        return t;
    }
    return L.dark ? dark_looks[tok] : light_looks[tok];
}

/* The colours change with the look, without a change of the document. */
static uint64_t look_key(void) { return (uint64_t)(L.dark ? 1 : 0) | (app.high_contrast ? 2u : 0u); }

static int line_spans(void *user, const BareDoc *doc, int line, BareHighlight *out, int cap) {
    (void)doc;
    EdDoc *d = user;
    if (!d->syn || cap <= 0) return 0;
    EdSpan sp[128];
    int n = edsyntax_spans(d->syn, &d->text, line, sp, cap < 128 ? cap : 128);
    int k = 0;
    for (int i = 0; i < n && k < cap; i++) {
        TokLook t = tok_look(sp[i].tok);
        if (!t.a && !t.style) continue;
        out[k++] = (BareHighlight){ .start = sp[i].start, .end = sp[i].end, .color = BARE_RGBA(t.r, t.g, t.b, t.a),
                                    .weight = (t.style & 1) ? BARE_BOLD : 0, .italic = (t.style & 2) != 0,
                                    .underline = (t.style & 4) != 0 };
    }
    return k;
}

/* ---- the find bar's regular expressions ------------------------------------------------------------------------ */

static const char *f_prepare(void *user, const char *query, int flags) {
    (void)user;
    flags &= ED_FIND_CASE | ED_FIND_WORD | ED_FIND_REGEX;
    if (!F.tried || strcmp(query, F.query) != 0 || flags != F.flags) {
        edregex_free(F.re);
        F.re = NULL;
        snprintf(F.query, sizeof F.query, "%s", query);
        F.flags = flags;
        F.tried = true;
        F.slow = F.told = false;
        char why[256] = "";
        F.re = edregex_compile(query, flags, why, sizeof why);
        if (!F.re) snprintf(F.err, sizeof F.err, "The pattern is not valid: %s", why);
    }
    if (!F.re) return F.err;
    if (F.slow) return "The pattern is too slow. The search stopped.";
    edregex_clear_stopped(F.re);
    edregex_time_limit(F.re, 250);   /* one pass through the document */
    return NULL;
}

static bool f_match(void *user, const char *line, int len, int from, int *start, int *end) {
    (void)user;
    if (!F.re || F.slow) return false;
    bool m = edregex_match(F.re, line, len, from, start, end);
    if (!m && edregex_too_slow(F.re)) F.slow = true;
    return m;
}

static int f_replace(void *user, const char *line, int len, int start, int end, const char *with, char *out, int cap) {
    (void)user;
    (void)end;
    return F.re ? edregex_substitute(F.re, line, len, start, with, out, cap) : -1;
}

static const BareFinder finder = { NULL, f_prepare, f_match, f_replace };

/* ---- saving ---------------------------------------------------------------------------------------------------- */

enum { SAVE_DONE, SAVE_ASKED, SAVE_FAILED };

/* A sheet takes the keys: the editor gives its focus away, so that Enter and Escape come to the sheet. */
static void open_sheet(int kind, uint32_t doc, int then) {
    S.kind = kind;
    S.doc = doc;
    S.then = then;
    bare_focus(0);
}

static const char *read_only_reason(uint32_t ro) {
    if (ro & ED_RO_ENCODING) return "Read-only: this file is not UTF-8.";
    if (ro & ED_RO_EOL) return "Read-only: this file has mixed line endings.";
    if (ro & ED_RO_ATTR) return "Read-only: the file has the read-only attribute.";
    if (ro & ED_RO_LINKS) return "Read-only: the file has more than one hard link.";
    if (ro & ED_RO_COPY) return "Read-only: this is a copy from the archive.";
    return NULL;
}

static const char *save_reason_ro(uint32_t ro) {
    if (ro & ED_RO_ENCODING) return "the file is not UTF-8";
    if (ro & ED_RO_EOL) return "the file has mixed line endings";
    if (ro & ED_RO_COPY) return "it is a copy from the archive";
    return "the file is read-only";
}

static const char *err_reason(PlatErr e, bool write) {
    switch (e) {
    case PLAT_ERR_SHARING_VIOLATION: case PLAT_ERR_LOCK_VIOLATION: return "another app has the file open";
    case PLAT_ERR_ACCESS_DENIED: return "you do not have permission";
    case PLAT_ERR_FILE_NOT_FOUND: case PLAT_ERR_PATH_NOT_FOUND: return "the file was moved or deleted";
    case PLAT_ERR_WRITE_PROTECT: return "the drive is read-only";
    case PLAT_ERR_DISK_FULL: case PLAT_ERR_HANDLE_DISK_FULL: return "the disk is full";
    default: return write ? "Windows refused the write" : "Windows refused the read";
    }
}

static void save_failed(const EdDoc *d, const char *reason) {
    app_toast("\"%s\" was not saved: %s. The file on disk did not change.", d->name, reason);
}

/* Saves one document. force: "Overwrite" after "changed on disk". then: what continues after Overwrite. */
static int save_doc(EdDoc *d, bool force, int then) {
    if (!has_text(d)) { app_toast("%s", NO_DOC); return SAVE_FAILED; }
    if (d->info.read_only) { save_failed(d, save_reason_ro(d->info.read_only)); return SAVE_FAILED; }
    char said[NAME_MAX_U8 + 16];
    snprintf(said, sizeof said, "Saved \"%s\".", d->name);
    if (!bare_doc_modified(d->doc)) { bare_announce(said, false); return SAVE_DONE; }
    wchar_t api[ADDR_MAX];
    path_for_api(api, ADDR_MAX, d->path);
    PlatErr err = PLAT_ERR_SUCCESS;
    EdSave r = edfile_save_lines(api, &d->info, &d->text, force, &err);
    switch (r) {
    case ED_SAVE_OK:
        bare_doc_mark_saved(d->doc);
        bare_announce(said, false);
        return SAVE_DONE;
    case ED_SAVE_CHANGED:
        open_sheet(SHEET_CHANGED, d->uid, then);
        return SAVE_ASKED;
    case ED_SAVE_READ_ONLY: save_failed(d, "the file is read-only"); return SAVE_FAILED;
    case ED_SAVE_TOO_LARGE: save_failed(d, "the text is larger than 16 MB"); return SAVE_FAILED;
    case ED_SAVE_KEPT:
        app_toast("\"%s\" was not saved: %s. The file is no longer on the disk. The new text is in the file "
                  "\"%s.~conq-<numbers>.tmp\" in the same folder.", d->name, err_reason(err, true), d->name);
        return SAVE_FAILED;
    default: save_failed(d, err_reason(err, true)); return SAVE_FAILED;
    }
}

int ui_coder_unsaved(void) {
    int n = 0;
    for (int i = 0; i < W.count; i++) n += modified(W.docs[i]);
    if (P.doc && P.owned) n += modified(P.doc);
    return n;
}

int ui_coder_unsaved_paths(const wchar_t **out, int cap) {
    int n = 0;
    for (int i = 0; i < W.count && n < cap; i++)
        if (modified(W.docs[i])) out[n++] = W.docs[i]->path;
    if (P.doc && P.owned && modified(P.doc) && n < cap) out[n++] = P.doc->path;
    return n;
}

void ui_coder_reload(const wchar_t *path) {
    for (int i = 0; i < W.count; i++)
        if (!modified(W.docs[i]) && !_wcsicmp(W.docs[i]->path, path)) reload(W.docs[i]);
    if (P.doc && P.owned && !modified(P.doc) && !_wcsicmp(P.doc->path, path)) reload(P.doc);
}

/* "Save all" of the close-window sheet: saves each document, then closes the window. */
static void save_all_then_close(void) {
    S.kind = SHEET_NONE;
    for (int i = 0; i < W.count; i++) {
        EdDoc *d = W.docs[i];
        if (!modified(d)) continue;
        int r = save_doc(d, false, THEN_WINDOW);
        if (r == SAVE_ASKED) return;     /* the changed-on-disk sheet; Overwrite continues here */
        if (r == SAVE_FAILED) return;    /* the toast says why; the window stays */
    }
    bare_window_close();
}

static void ask_close(EdDoc *d) {
    if (!d) return;
    if (modified(d)) open_sheet(SHEET_DOC, d->uid, THEN_NONE);
    else close_doc(d);
}

void ui_coder_window_close(void) {
    if (P.doc && P.owned && modified(P.doc)) preview_to_workspace(false);
    if (!ui_coder_unsaved()) { bare_window_close(); return; }
    ui_coder_show(true);
    open_sheet(SHEET_WINDOW, 0, THEN_NONE);
}

/* ---- opening ----------------------------------------------------------------------------------------------------- */

bool ui_coder_shown(void) { return W.shown; }
bool ui_coder_tab_wanted(void) { return W.shown || W.count > 0; }

void ui_coder_show(bool on) {
    if (on == W.shown) return;
    W.shown = on;
    if (on) {
        W.focus_next = true;
        app.menu = MENU_NONE;
        app_end_edit();
    } else if (W.count && bare_editor_focused(active_doc()->doc)) {
        bare_focus(0);
    }
}

bool ui_coder_open(const wchar_t *path) {
    if (!path || !path[0]) return false;
    uint32_t a = plat_attrs(path);
    char name[NAME_MAX_U8];
    u8_from_w(name, sizeof name, path_leaf(path), -1);
    if (a == PLAT_ATTR_INVALID) { app_toast("\"%s\" is not there.", name); return false; }
    if (a & PLAT_ATTR_DIRECTORY) { app_toast("Name a file to open it in the editor."); return false; }
    int i = find_path(path);
    if (i >= 0) {
        W.active = i;
    } else if (P.doc && P.owned && !_wcsicmp(P.doc->path, path)) {
        preview_to_workspace(false);
    } else {
        if (W.count >= ED_DOCS_MAX) { app_toast("Close a document first. The editor opens 32 documents at most."); return false; }
        EdDoc *d = doc_new(path, NULL, 0);
        if (!d || !docs_add(d)) { doc_free(d); return false; }
    }
    W.shown = false;
    ui_coder_show(true);
    return true;
}

bool ui_coder_open_at(const wchar_t *path, int line, int col, int len) {
    if (!ui_coder_open(path)) return false;
    int i = find_path(path);
    if (i < 0) return true;
    EdDoc *d = W.docs[i];
    d->go = true;
    d->go_line = line;
    d->go_col = col;
    d->go_len = len;
    return true;
}

/* Selects the place that ui_coder_open_at asked for, when the text is there. */
static void go_now(EdDoc *d) {
    if (!d->go || !d->loaded) return;
    d->go = false;
    if (!has_text(d)) return;
    int lines = bare_doc_lines(d->doc), n = 0;
    int line = d->go_line < 0 ? 0 : d->go_line >= lines ? lines - 1 : d->go_line;
    if (line < 0) return;
    bare_doc_line(d->doc, line, &n);
    int a = d->go_col < 0 ? 0 : d->go_col > n ? n : d->go_col;
    int b = a + (d->go_len > 0 ? d->go_len : 0);
    if (b > n) b = n;
    bare_doc_select(d->doc, (BareTextPos){ line, a }, (BareTextPos){ line, b });
    d->hex_on = false;   /* the text shows the place */
    if (d == active_doc() && W.shown) W.focus_next = true;
}

/* A workspace document that just loaded: when another document has the same file, that one stays. */
static void dedupe(EdDoc *d) {
    for (int i = 0; i < W.count; i++) {
        EdDoc *o = W.docs[i];
        if (o == d || !same_file(o, d)) continue;
        bool was_active = active_doc() == d;
        close_doc(d);
        if (was_active) W.active = doc_index(o);
        return;
    }
}

/* ---- the frame --------------------------------------------------------------------------------------------------- */

void ui_coder_init(void) {
    W.loader = edload_start(wake, NULL);
    W.wrap = db_get_bool("coder.wrap", false);
    W.minimap = db_get_bool("coder.minimap", true);
}

void ui_coder_quit(void) {
    ui_coder_find_quit();   /* the folder search and replace workers end first */
    free(Y.all);
    free(Y.hits);
    Y.all = NULL;
    Y.hits = NULL;
    Y.open = false;
    for (int i = 0; i < W.count; i++) doc_free(W.docs[i]);
    free(W.docs);
    W.docs = NULL;
    W.count = W.cap = 0;
    if (P.doc && P.owned) doc_free(P.doc);
    P.doc = NULL;
    edload_stop(W.loader);
    W.loader = NULL;
    edregex_free(F.re);
    F.re = NULL;
    edsyntax_release_all();
}

/* The document on the screen. */
static EdDoc *visible(void) {
    if (W.shown) return active_doc();
    return P.drawn ? P.doc : NULL;
}

void ui_coder_frame(void) {
    bool down = bare_key_down(BARE_KEY_ESCAPE);
    esc_now = down && !esc_prev;
    esc_prev = down;
    for (int i = 0; i < W.count; i++) {
        EdDoc *d = W.docs[i];
        if (take(d)) { dedupe(d); i = -1; }   /* the list can change: start again */
    }
    for (int i = 0; i < W.count; i++) go_now(W.docs[i]);
    ui_coder_find_frame();
    if (P.doc && P.owned && take(P.doc)) {
        for (int i = 0; i < W.count; i++) {   /* the file is open in the workspace: show that document */
            if (!same_file(W.docs[i], P.doc)) continue;
            doc_free(P.doc);
            P.doc = W.docs[i];
            P.owned = false;
            break;
        }
    }
    EdDoc *v = visible();
    if (v && v->syn && v->doc && edsyntax_work(v->syn, &v->text, 4.0)) bare_wake();
    /* Up and Down: main.c unbinds them for the single-line fields; the editor needs them */
    bool arrows = v && v->doc && bare_editor_focused(v->doc);
    if (arrows != W.arrows) {
        W.arrows = arrows;
        bare_edit_bind(BARE_KEY_UP, 0, arrows ? BARE_EDIT_UP : BARE_EDIT_NONE);
        bare_edit_bind(BARE_KEY_DOWN, 0, arrows ? BARE_EDIT_DOWN : BARE_EDIT_NONE);
    }
    if (F.slow && !F.told) {
        F.told = true;
        app_toast("The pattern is too slow. The search stopped.");
    }
    if (S.kind && S.kind != SHEET_WINDOW && !by_uid(S.doc)) S.kind = SHEET_NONE;
    if (Y.open && !by_uid(Y.doc)) Y.open = false;
}

/* ---- keys -------------------------------------------------------------------------------------------------------- */

bool ui_coder_owns_keys(void) {
    if (W.shown) return true;
    return P.doc && P.doc->doc && bare_editor_focused(P.doc->doc);
}

bool ui_coder_focus_stop(void) {
    EdDoc *v = visible();
    return has_text(v);
}

bool ui_coder_focused(void) {
    EdDoc *v = visible();
    return v && v->doc && bare_editor_focused(v->doc);
}

void ui_coder_focus(void) {
    EdDoc *v = visible();
    if (has_text(v)) bare_focus(editor_id(v));
}

bool ui_coder_keys(void) {
    bool c = bare_key_down(BARE_KEY_CTRL), s = bare_key_down(BARE_KEY_SHIFT), a = bare_key_down(BARE_KEY_ALT);
    Tab *t = active_tab();
    int id = UC_NONE;
    if (c && !s && bare_key_pressed(BARE_KEY_S)) id = UC_CODER_SAVE;
    else if (c && !s && bare_key_pressed(BARE_KEY_W)) id = UC_CODER_CLOSE;
    else if (c && bare_key_pressed(BARE_KEY_PAGE_DOWN)) id = UC_CODER_NEXT;
    else if (c && bare_key_pressed(BARE_KEY_PAGE_UP)) id = UC_CODER_PREVIOUS;
    else if (c && s && bare_key_pressed(BARE_KEY_F)) id = UC_CODER_FOLDER;
    else if (c && !s && bare_key_pressed(BARE_KEY_F)) id = UC_CODER_FIND;
    else if (c && !s && bare_key_pressed(BARE_KEY_H)) id = UC_CODER_REPLACE;
    else if (c && !s && bare_key_pressed(BARE_KEY_G)) id = UC_CODER_GOTO;
    else if (c && s && bare_key_pressed(BARE_KEY_O)) id = UC_CODER_SYMBOL;
    else if (a && !c && bare_key_pressed(BARE_KEY_Z)) id = UC_CODER_WRAP;
    if (id == UC_NONE) return false;
    ui_cmd(id, t);
    return true;
}

/* ---- commands ---------------------------------------------------------------------------------------------------- */

static EdDoc *need_text(void) {
    EdDoc *d = current();
    if (!has_text(d)) { app_toast("%s", NO_DOC); return NULL; }
    return d;
}

/* A workspace document that a command acts on comes to the screen. */
static void bring(EdDoc *d) {
    if (d != P.doc || !P.drawn) {
        int i = doc_index(d);
        if (i >= 0) { W.active = i; ui_coder_show(true); }
    }
}

/* The document goes into the workspace (also the preview's own) and the workspace shows it. */
static void to_workspace(EdDoc *d) {
    if (d == P.doc && P.owned) preview_to_workspace(false);
    int i = doc_index(d);
    if (i >= 0) W.active = i;
    ui_coder_show(true);
}

/* ---- hex view ---------------------------------------------------------------------------------------------------- */

/* Shows the hex view of the document's file in the workspace. */
static bool hex_show(EdDoc *d) {
    if (!d->loaded) { app_toast("Opening \"%s\"", d->name); return false; }
    if (d->info.kind == ED_KIND_ONLINE_ONLY) {   /* a read would download it */
        app_toast("\"%s\" is online-only. Download it to open it here.", d->name);
        return false;
    }
    if (!d->hex) {
        d->hex = ui_hex_open(d->path, d->uid);
        if (!d->hex) {
            app_toast("\"%s\" could not be read: %s.", d->name, err_reason(plat_last_error(), false));
            return false;
        }
    }
    to_workspace(d);
    d->hex_on = true;
    bare_focus(BARE_IDI("hex_list", d->uid));
    return true;
}

/* ---- go to symbol ------------------------------------------------------------------------------------------------- */

static char lower_c(char c) { return c >= 'A' && c <= 'Z' ? (char)(c - 'A' + 'a') : c; }

/* As the palette ranks: the start of the name, the start of a word, a part of the name, the letters in order.
 * Higher is better; 0: no match. */
static int sym_score(const char *name, const char *q) {
    if (!q[0]) return 1;
    size_t n = strlen(q), m = strlen(name);
    for (size_t i = 0; i + n <= m; i++) {
        size_t k = 0;
        while (k < n && lower_c(name[i + k]) == lower_c(q[k])) k++;
        if (k < n) continue;
        if (i == 0) return 1000 - (int)m;
        char before = name[i - 1];
        if (before == '_' || before == ' ' || before == '.' || before == ':' || (name[i] >= 'A' && name[i] <= 'Z'))
            return 700 - (int)m;
        return 500 - (int)m;
    }
    size_t k = 0;
    for (size_t i = 0; i < m && k < n; i++)
        if (lower_c(name[i]) == lower_c(q[k])) k++;
    return k == n ? 100 - (int)m / 4 : 0;
}

static int by_score(const void *a, const void *b) {
    const SymHit *x = a, *y = b;
    if (x->score != y->score) return y->score - x->score;
    return x->sym - y->sym;   /* the order of the lines */
}

static void sym_rank(void) {
    Y.nhits = 0;
    for (int i = 0; i < Y.count; i++) {
        int s = sym_score(Y.all[i].name, Y.text);
        if (s) Y.hits[Y.nhits++] = (SymHit){ i, Y.text[0] ? s : 0 };
    }
    if (Y.text[0]) qsort(Y.hits, (size_t)Y.nhits, sizeof *Y.hits, by_score);
}

static bool picker_open(EdDoc *d) {
    if (!d->syn || edsyntax_too_large(d->syn)) { app_toast("This document has no symbols."); return false; }
    double until = bare_time() + 1.5;   /* the symbols need the whole tree */
    while (edsyntax_work(d->syn, &d->text, 50.0) && bare_time() < until) {}
    if (!Y.all) Y.all = malloc(sizeof *Y.all * SYM_MAX);
    if (!Y.hits) Y.hits = malloc(sizeof *Y.hits * SYM_MAX);
    if (!Y.all || !Y.hits) return false;
    int n = edsyntax_symbols(d->syn, &d->text, Y.all, SYM_MAX);
    Y.count = 0;
    for (int i = 0; i < n; i++) {   /* one row for a name on a line ("typedef enum Group {...} Group;" gives two) */
        bool twice = false;
        for (int k = Y.count - 1; k >= 0 && Y.all[k].line == Y.all[i].line && !twice; k--)
            twice = !strcmp(Y.all[k].name, Y.all[i].name);
        if (!twice) Y.all[Y.count++] = Y.all[i];
    }
    if (Y.count <= 0) { app_toast("This document has no symbols."); return false; }
    Y.open = true;
    Y.doc = d->uid;
    Y.text[0] = 0;
    Y.seen[0] = 1;   /* differs from any text: rank on the first frame */
    Y.hot = 0;
    Y.seq++;
    Y.frames = 0;
    app.menu = MENU_NONE;
    bare_focus(0);
    return true;
}

static void picker_close(EdDoc *d) {
    Y.open = false;
    if (!d) return;
    if (W.shown) W.focus_next = true;
    else bare_focus(editor_id(d));
}

static void picker_go(EdDoc *d, const EdSymbol *s) {
    int lines = bare_doc_lines(d->doc), n = 0;
    if (s->line < 0 || s->line >= lines) { picker_close(d); return; }
    bare_doc_line(d->doc, s->line, &n);
    int a = s->col < 0 ? 0 : s->col > n ? n : s->col;
    int b = a + (int)strlen(s->name);
    if (b > n) b = n;
    bare_doc_select(d->doc, (BareTextPos){ s->line, a }, (BareTextPos){ s->line, b });
    d->hex_on = false;
    picker_close(d);
}

static void picker(bool top) {
    EdDoc *d = by_uid(Y.doc);
    if (!has_text(d)) { Y.open = false; return; }
    Y.frames++;
    if (top && esc_now) { picker_close(d); return; }
    if (strcmp(Y.text, Y.seen) != 0) {
        snprintf(Y.seen, sizeof Y.seen, "%s", Y.text);
        sym_rank();
        Y.hot = 0;
        Y.follow = true;
    }
    const EdSymbol *chosen = NULL;
    bool outside = false;   /* a click outside the picker closes it */
    if (top && Y.nhits) {
        int to = Y.hot;
        if (bare_key_pressed(BARE_KEY_DOWN)) to = (Y.hot + 1) % Y.nhits;
        else if (bare_key_pressed(BARE_KEY_UP)) to = (Y.hot + Y.nhits - 1) % Y.nhits;
        else if (bare_key_pressed(BARE_KEY_PAGE_DOWN)) to = Y.hot + SYM_ROWS < Y.nhits ? Y.hot + SYM_ROWS : Y.nhits - 1;
        else if (bare_key_pressed(BARE_KEY_PAGE_UP)) to = Y.hot > SYM_ROWS ? Y.hot - SYM_ROWS : 0;
        if (to != Y.hot) { Y.hot = to; Y.follow = true; }
    }
    bool shown = Y.frames > 1;
    float w = app.win.x - 80 < 600 ? app.win.x - 80 : 600;
    float list_h = (float)(Y.nhits < SYM_ROWS ? Y.nhits : SYM_ROWS) * SYM_ROW;
    char label[NAME_MAX_U8 + 32];
    snprintf(label, sizeof label, "Symbols of \"%s\"", d->name);
    bare_stack(.id = BARE_ID("sym_scrim"), .position = BARE_ABSOLUTE, .width = BARE_GROW, .height = BARE_GROW,
               .a11y = { .role = BARE_ROLE_DIALOG, .label = "Go to symbol" }, .align = BARE_START,
               .justify = BARE_CENTER, .color = BARE_RGBA(0, 0, 0, L.dark ? 70 : 40), .animate = L.ui) {
        if (bare_this().clicked && Y.frames > 2) outside = true;
        bare_column(.width = BARE_GROW, .align = BARE_CENTER, .pad = { app.win.y * 0.14f, 0, 0, 0 }, .passthrough = true) {
            bare_column(.id = BARE_IDI("sym_picker", Y.seq), .width = w, .padding = 8, .gap = 2, .radius = 18,
                        .glass = L.liquid ? L.glass_menu : (BareGlass){ 0 }, .color = L.liquid ? BARE_CLEAR : L.bar,
                        .border = 1, .border_color = L.hairline, .shadow = L.float_shadow,
                        .opacity = shown ? 1.0f : BARE_ZERO, .scale = shown ? 1.0f : 0.96f,
                        .offset = { 0, shown ? 0.0f : -10.0f }, .animate = L.ui) {
                bare_row(.width = BARE_GROW, .height = 50, .pad = { 0, 12, 0, 14 }, .gap = 12, .align = BARE_CENTER) {
                    ui_icon(IC_LIST, 16, L.accent);
                    BareBox plain = { .color = { 0, 0, 0, 0 }, .border = 0 };
                    BareTextStyle ts = { .font = app.font, .size = 17, .color = L.text };
                    if (Y.frames <= 2) bare_focus(BARE_ID("sym_field"));
                    BareState f = bare_input(Y.text, sizeof Y.text, .id = BARE_ID("sym_field"), .style = &plain,
                                             .text_style = &ts, .width = BARE_GROW, .caret = L.accent,
                                             .placeholder = "Type a part of the name", .label = label);
                    if (f.submitted && Y.nhits) chosen = &Y.all[Y.hits[Y.hot < Y.nhits ? Y.hot : 0].sym];
                    bare_stack(.height = 22, .pad = { 0, 7, 0, 7 }, .radius = L.r_chip, .align = BARE_CENTER,
                               .border = 1, .border_color = L.hairline) {
                        bare_text("Esc", .font = app.display, .size = 11, .color = L.faint, .nowrap = true);
                    }
                }
                bare_box(.width = BARE_GROW, .height = 1, .color = L.hairline);
                bare_box(.height = 4);
                if (!Y.nhits) {
                    bare_row(.width = BARE_GROW, .height = 40, .pad = { 0, 14, 0, 14 }, .align = BARE_CENTER) {
                        bare_text("Nothing matches", .font = app.font, .size = 13, .color = L.faint);
                    }
                } else {
                    bare_column(.id = BARE_IDI("sym_list", Y.seq), .width = BARE_GROW, .height = list_h,
                                .scroll = BARE_SCROLL_Y, .a11y = { .role = BARE_ROLE_LIST, .label = "Symbols" }) {
                        BareState ls = bare_this();
                        if (Y.follow) {
                            Y.follow = false;
                            float top_y = (float)Y.hot * SYM_ROW;
                            if (top_y < ls.scroll.y) bare_scroll_to(BARE_IDI("sym_list", Y.seq), -1, top_y, true);
                            else if (top_y + SYM_ROW > ls.scroll.y + list_h)
                                bare_scroll_to(BARE_IDI("sym_list", Y.seq), -1, top_y + SYM_ROW - list_h, true);
                        }
                        bare_visible(i, Y.nhits, SYM_ROW) {
                            const EdSymbol *s = &Y.all[Y.hits[i].sym];
                            bool hot = i == Y.hot;
                            char where[32], value[64];
                            snprintf(where, sizeof where, "Line %d", s->line + 1);
                            snprintf(value, sizeof value, "%s, %s", s->kind, where);
                            bare_row(.id = BARE_IDI("sym_row", Y.seq * 8192u + (uint32_t)i), .width = BARE_GROW,
                                     .height = SYM_ROW, .pad = { 0, 12, 0, 12 }, .gap = 12, .align = BARE_CENTER,
                                     .radius = L.r_control, .color = hot ? L.accent_soft : BARE_CLEAR,
                                     .hover = { .color = hot ? L.accent_soft : L.hover },
                                     .a11y = { .role = BARE_ROLE_LIST_ITEM, .label = s->name, .value = value,
                                               .selected = hot, .index = i + 1, .count = Y.nhits },
                                     .animate = L.fast) {
                                if (bare_this().clicked) chosen = s;
                                if (hot)
                                    bare_box(.position = BARE_ABSOLUTE, .x = 0, .y = 10, .width = 3, .height = 16,
                                             .radius = 1.5f, .color = L.rail, .passthrough = true);
                                bare_row(.width = BARE_GROW, .align = BARE_CENTER, .clip = true) {
                                    bare_text(s->name, .font = app.font, .size = 13.5f, .color = L.text, .nowrap = true,
                                              .ellipsis = true, .weight = hot ? BARE_SEMIBOLD : BARE_REGULAR,
                                              .shadow = L.text_shadow);
                                }
                                bare_text(where, .font = app.display, .size = 11, .color = L.faint, .nowrap = true,
                                          .shadow = L.text_shadow);
                                bare_text(s->kind, .font = app.display, .size = 10, .nowrap = true,
                                          .color = hot ? L.accent : L.faint, .transform = BARE_UPPERCASE,
                                          .letter_spacing = 1.4f, .shadow = L.text_shadow);
                            }
                        }
                    }
                }
            }
        }
    }
    if (chosen) picker_go(d, chosen);
    else if (outside) picker_close(d);
}

bool ui_coder_run(int id, const char *const *argv, int argc) {
    EdDoc *d;
    switch (id) {
    case UC_CODER_SAVE:
        d = current();
        if (!has_text(d)) { app_toast("%s", NO_DOC); return false; }
        return save_doc(d, false, THEN_NONE) != SAVE_FAILED;
    case UC_CODER_CLOSE:
        d = current();
        if (!d) { app_toast("%s", NO_DOC); return false; }
        ask_close(d);
        return true;
    case UC_CODER_NEXT: case UC_CODER_PREVIOUS:
        if (!W.count) { app_toast("%s", NO_DOC); return false; }
        if (W.shown) W.active = (W.active + (id == UC_CODER_NEXT ? 1 : W.count - 1)) % W.count;
        ui_coder_show(true);
        W.focus_next = true;
        return true;
    case UC_CODER_FIND: case UC_CODER_REPLACE:
        if (!(d = need_text())) return false;
        bring(d);
        bare_editor_open(d->doc, id == UC_CODER_FIND ? BARE_EDITOR_BAR_FIND : BARE_EDITOR_BAR_REPLACE);
        return true;
    case UC_CODER_GOTO: {
        if (!(d = need_text())) return false;
        bring(d);
        if (argc < 1) { bare_editor_open(d->doc, BARE_EDITOR_BAR_GOTO); return true; }
        long line = strtol(argv[0], NULL, 10);
        int lines = bare_doc_lines(d->doc);
        if (line < 1) line = 1;
        if (line > lines) line = lines;
        BareTextPos p = { (int)line - 1, 0 };
        bare_doc_select(d->doc, p, p);
        bare_editor_open(d->doc, BARE_EDITOR_BAR_NONE);
        bare_focus(editor_id(d));
        return true;
    }
    case UC_CODER_WRAP:
        W.wrap = !W.wrap;
        db_set_bool("coder.wrap", W.wrap);
        return true;
    case UC_CODER_MINIMAP:
        W.minimap = !W.minimap;
        db_set_bool("coder.minimap", W.minimap);
        return true;
    case UC_CODER_SYMBOL:
        if (!(d = need_text())) return false;
        return picker_open(d);
    case UC_CODER_HEX:
        d = current();
        if (!d) { app_toast("%s", NO_DOC); return false; }
        if (d->hex_on && W.shown && d == active_doc()) {   /* the hex view is on the screen: back to the text */
            d->hex_on = false;
            W.focus_next = true;
            return true;
        }
        return hex_show(d);
    case UC_CODER_FOLDER:   /* ui_commands.c gives the folder; here: the folder of the tab */
        return ui_coder_find_open(NULL);
    default:
        return false;
    }
}

/* ---- drawing ----------------------------------------------------------------------------------------------------- */

static void draw_editor(EdDoc *d, bool preview) {
    BareTheme saved = *bare_theme(), th = saved;   /* the editor reads the theme for its gutter and its marks */
    BareColor back = surface();
    th.text = L.text;
    th.muted = L.muted;
    th.accent = L.accent;
    th.border = L.hairline;
    th.surface = back;
    th.input.color = back;
    bare_set_theme(&th);
    BareBox box = { .padding = preview ? 6.0f : 8.0f, .radius = L.liquid ? (preview ? 12.0f : 10.0f) : 2.0f,
                    .color = back, .border = 1, .border_color = L.field_border };
    if (preview) box.radius = L.liquid ? 12.0f : 4.0f;
    BareId id = editor_id(d);
    if (!preview && W.focus_next && !S.kind) { W.focus_next = false; bare_focus(id); }
    uint64_t ver = edsyntax_version(d->syn);
    bare_editor(d->doc, .id = id, .style = &box, .size = preview ? 12.0f : 13.0f, .line_height = 1.45f,
                .tab_size = d->indent.width, .spaces = !d->indent.tabs, .line_numbers = !preview,
                .wrap = preview || W.wrap, .highlight_line = !preview, .read_only = d->info.read_only != 0,
                .comment = d->comment[0] ? d->comment : NULL, .auto_close = edlang_pairs(d->lang),
                .spans = d->syn ? line_spans : NULL, .spans_user = d, .spans_version = ver * 4 + look_key(),
                .finder = &finder, .minimap = !preview && W.minimap, .label = d->label, .caret = L.accent,
                .selection = alpha_of(L.accent, L.dark ? 110 : 80));
    bare_set_theme(&saved);
}

static void size_text(char *out, int cap, uint64_t size) { fmt_size(out, cap, size); }

/* What shows in place of the editor: binary, too large, online-only, long line, a read error. */
static void notice(EdDoc *d) {
    char msg[NAME_MAX_U8 + 160], size[32];
    bool hex = false;
    switch (d->info.kind) {
    case ED_KIND_HEX:
        if (d->info.longest_line > ED_LINE_MAX)
            snprintf(msg, sizeof msg, "\"%s\" has a very long line. It opens in the hex view.", d->name);
        else { snprintf(msg, sizeof msg, "\"%s\" is not a text file.", d->name); hex = true; }
        break;
    case ED_KIND_TOO_LARGE:
        size_text(size, sizeof size, d->info.disk.size);
        snprintf(msg, sizeof msg, "\"%s\" is %s. The editor opens files up to 16 MB.", d->name, size);
        hex = true;
        break;
    case ED_KIND_ONLINE_ONLY:
        snprintf(msg, sizeof msg, "\"%s\" is online-only. Download it to open it here.", d->name);
        break;
    default:
        snprintf(msg, sizeof msg, "\"%s\" could not be read: %s.", d->name, err_reason(d->err, false));
        break;
    }
    bare_column(.width = BARE_GROW, .height = BARE_GROW, .padding = 18, .gap = 12, .align = BARE_CENTER,
                .justify = BARE_CENTER) {
        ui_icon(IC_INFO, 26, L.faint);
        bare_text(msg, .font = app.font, .size = L.font, .color = L.text, .align = BARE_CENTER,
                  .shadow = L.text_shadow);
        if (hex && ui_button(BARE_IDI("coder_hex", d->uid), 0, "Show in hex view", true, false).clicked)
            ui_cmd(UC_CODER_HEX, active_tab());
    }
}

static void opening(EdDoc *d) {
    char msg[NAME_MAX_U8 + 32];
    snprintf(msg, sizeof msg, "Opening \"%s\"", d->name);
    bare_column(.width = BARE_GROW, .height = BARE_GROW, .align = BARE_CENTER, .justify = BARE_CENTER) {
        bare_text(msg, .font = app.font, .size = L.font, .color = L.faint, .shadow = L.text_shadow);
    }
}

static void body(EdDoc *d, bool preview) {
    if (!preview && d->loaded && !d->hex_tried && d->info.kind == ED_KIND_HEX && d->info.longest_line > ED_LINE_MAX) {
        d->hex_tried = true;   /* "It opens in the hex view." */
        d->hex_on = true;
    }
    if (!preview && d->loaded && d->hex_on && !d->hex) {
        d->hex = ui_hex_open(d->path, d->uid);
        if (!d->hex) {
            d->hex_on = false;
            app_toast("\"%s\" could not be read: %s.", d->name, err_reason(plat_last_error(), false));
        }
    }
    if (!d->loaded) {
        opening(d);
    } else if (!preview && d->hex_on && d->hex) {
        if (ui_hex_draw(d->hex)) {   /* Escape: back to the text, or to the notice */
            d->hex_on = false;
            W.focus_next = true;
        }
    } else if (d->info.kind != ED_KIND_TEXT || !d->doc) {
        notice(d);
    } else {
        draw_editor(d, preview);
    }
}

static void changes_dot(void) {
    bare_box(.width = 8, .height = 8, .radius = 4, .color = L.accent);
}

/* ---- the preview ------------------------------------------------------------------------------------------------- */

static bool binary_ext(const char *x) {
    static const char *b[] = { "exe", "dll", "sys", "msi", "zip", "7z", "rar", "gz", "tgz", "xz", "bz2", "tar", "cab",
                               "iso", "img", "vhd", "vhdx", "pdf", "doc", "docx", "xls", "xlsx", "ppt", "pptx", "odt",
                               "jpg", "jpeg", "png", "gif", "webp", "bmp", "heic", "avif", "ico", "tif", "tiff", "psd",
                               "mp3", "wav", "flac", "ogg", "m4a", "aac", "wma", "mp4", "mkv", "mov", "webm", "avi",
                               "wmv", "m4v", "ttf", "otf", "woff", "woff2", "obj", "lib", "pdb", "o", "a", "so",
                               "class", "jar", "pyc", "db", "sqlite", "lnk", "bin", "dat" };
    for (int i = 0; i < countof(b); i++) if (_stricmp(x, b[i]) == 0) return true;
    return false;
}

bool ui_coder_preview_wants(Tab *t, const FsEntry *e, bool show, const wchar_t *copy, bool text_type) {
    wchar_t path[ADDR_MAX];
    path[0] = 0;
    bool unknown = false;
    if (show && t && e && !fs_is_dir(e) && (!t->arc || copy)) {
        const char *x = e->name + e->ext;
        bool cand = text_type;
        if (!cand && e->size <= ED_TEXT_MAX && !binary_ext(x)) cand = unknown = true;
        if (cand) {
            if (copy) { wcsncpy(path, copy, ADDR_MAX - 1); path[ADDR_MAX - 1] = 0; }
            else tab_entry_path(t, e, path, ADDR_MAX);
        }
    }
    if (wcscmp(path, P.path) != 0) {
        preview_leave();
        wcscpy(P.path, path);
        P.since = bare_time();
        P.unknown = unknown;
        P.dropped = false;
        P.flags = copy ? ED_LOAD_COPY : 0;
        if (path[0]) {
            snprintf(P.name, sizeof P.name, "%s", e->name);
            P.size = e->size;
            P.mtime = e->mtime;
        }
    }
    P.drawn = false;
    if (!P.path[0] || P.dropped) return false;
    if (!P.doc) {
        double wait = PREVIEW_DELAY - (bare_time() - P.since);
        if (wait > 0) {
            bare_wake_in((float)wait);
        } else {
            int i = find_path(P.path);
            if (i >= 0) { P.doc = W.docs[i]; P.owned = false; }
            else { P.doc = doc_new(P.path, P.name, P.flags); P.owned = P.doc != NULL; }
        }
    }
    if (P.unknown) {   /* only a text file shows the editor; the others keep their classic preview */
        if (!P.doc || !P.doc->loaded) return false;
        if (P.doc->info.kind != ED_KIND_TEXT) {
            if (P.owned) doc_free(P.doc);
            P.doc = NULL;
            P.owned = false;
            P.dropped = true;
            return false;
        }
    }
    return true;
}

static void open_preview_in_editor(void) {
    if (P.doc && P.owned) preview_to_workspace(false);
    else if (P.doc) { int i = doc_index(P.doc); if (i >= 0) W.active = i; }
    else if (P.path[0]) { ui_coder_open(P.path); return; }
    ui_coder_show(true);
}

void ui_coder_preview_draw(void) {
    EdDoc *d = P.doc;
    P.drawn = d != NULL;
    bool changed = modified(d);
    bool can_save = changed && has_text(d) && !d->info.read_only;
    bare_column(.width = PREVIEW_W, .height = BARE_GROW, .padding = 14, .gap = 8) {
        bare_row(.width = BARE_GROW, .height = 30, .gap = 6, .align = BARE_CENTER) {
            bare_row(.width = BARE_GROW, .gap = 6, .align = BARE_CENTER, .clip = true) {
                bare_text(P.name, .font = app.font, .size = 14, .weight = BARE_SEMIBOLD, .color = L.text, .nowrap = true,
                          .ellipsis = true, .shadow = L.text_shadow);
                if (changed) changes_dot();
            }
            if (ui_icon_button(BARE_ID("cpv_save"), IC_SAVE, can_save, "Save (Ctrl+S)").clicked) ui_cmd(UC_CODER_SAVE, active_tab());
            if (ui_button(BARE_ID("cpv_open"), 0, "Open in editor", true, false).clicked) open_preview_in_editor();
        }
        char size[32], when[64], line[128];
        size_text(size, sizeof size, P.size);
        fmt_time(when, sizeof when, P.mtime);
        snprintf(line, sizeof line, "%s  \xC2\xB7  %s", size, when);
        bare_text(line, .font = app.font, .size = 11.5f, .color = L.muted, .nowrap = true, .ellipsis = true,
                  .shadow = L.text_shadow);
        const char *ro = d && d->loaded ? read_only_reason(d->info.read_only) : NULL;
        if (ro && d->info.kind == ED_KIND_TEXT)
            bare_text(ro, .font = app.font, .size = 11.5f, .color = L.text, .shadow = L.text_shadow);
        if (d) body(d, true);
        else bare_box(.width = BARE_GROW, .height = BARE_GROW);
    }
}

/* ---- the workspace ----------------------------------------------------------------------------------------------- */

static void doc_tabs(void) {
    int pick = -1, close = -1;
    float w = W.count ? (app.win.x - 520) / (float)W.count : 200;
    if (w > 220) w = 220;
    if (w < 110) w = 110;
    bare_row(.id = BARE_ID("coder_tabs"), .width = BARE_GROW, .height = 40, .pad = { 4, 8, 0, 8 }, .gap = 4,
             .align = BARE_CENTER, .scroll = BARE_SCROLL_X,
             .a11y = { .role = BARE_ROLE_TAB_LIST, .label = "Documents" }) {
        for (int i = 0; i < W.count; i++) {
            EdDoc *d = W.docs[i];
            bool on = i == W.active, dot = modified(d);
            char spoken[NAME_MAX_U8 + 24];
            snprintf(spoken, sizeof spoken, dot ? "%s, has changes" : "%s", d->name);
            bare_row(.id = BARE_IDI("coder_tab", d->uid), .width = w, .height = 30, .pad = { 0, 4, 0, 12 }, .gap = 6,
                     .align = BARE_CENTER, .radius = L.liquid ? 15.0f : 4.0f, .focusable = true,
                     .a11y = { .role = BARE_ROLE_TAB, .label = spoken, .selected = on, .index = i + 1, .count = W.count },
                     .color = on ? (L.liquid ? L.accent_soft : L.bar) : BARE_CLEAR, .hover = { .color = L.hover },
                     .border = 1, .border_color = on && !L.liquid ? L.hairline : BARE_CLEAR,
                     .focus = { .border_color = L.accent }, .animate = L.fast) {
                BareState s = bare_this();
                if (s.clicked || (s.focused && bare_key_pressed(BARE_KEY_ENTER))) pick = i;
                bare_row(.width = BARE_GROW, .gap = 6, .align = BARE_CENTER, .clip = true) {
                    bare_text(d->name, .font = app.font, .size = L.font, .color = on ? L.text : L.muted, .nowrap = true,
                              .ellipsis = true, .weight = on ? BARE_SEMIBOLD : BARE_REGULAR, .shadow = L.text_shadow);
                    if (dot) changes_dot();
                }
                bare_stack(.id = BARE_IDI("coder_tab_x", d->uid), .width = 22, .height = 22, .radius = L.liquid ? 11.0f : 4.0f,
                           .align = BARE_CENTER, .focusable = true,
                           .a11y = { .role = BARE_ROLE_BUTTON, .label = "Close document", .keys = on ? "Ctrl+W" : NULL },
                           .hover = { .color = L.hover }, .press = { .scale = 0.85f }, .focus = { .border_color = L.accent },
                           .border = 1, .border_color = BARE_CLEAR, .animate = L.fast) {
                    BareState x = bare_this();
                    if (x.clicked || (x.focused && bare_key_pressed(BARE_KEY_ENTER))) close = i;
                    ui_icon(IC_CLOSE, 9, L.muted);
                }
            }
        }
    }
    if (close >= 0) ask_close(W.docs[close]);
    else if (pick >= 0 && pick != W.active) { W.active = pick; W.focus_next = true; }
}

static void tool_sep(void) { bare_box(.width = 1, .height = 22, .color = L.hairline); }

static void tools(EdDoc *d) {
    Tab *t = active_tab();
    bool text = has_text(d);
    bool can_save = text && modified(d) && !d->info.read_only;
    bare_row(.id = BARE_ID("coder_tools"), .width = BARE_GROW, .height = 42, .pad = { 0, 8, 0, 8 }, .gap = 4,
             .align = BARE_CENTER, .a11y = { .role = BARE_ROLE_TOOLBAR, .label = "Editor tools" }) {
        if (ui_button(BARE_ID("ct_save"), IC_SAVE, "Save", can_save, false).clicked) ui_cmd(UC_CODER_SAVE, t);
        tool_sep();
        if (ui_button(BARE_ID("ct_find"), IC_SEARCH, "Find", text, false).clicked) ui_cmd(UC_CODER_FIND, t);
        if (ui_button(BARE_ID("ct_folder"), IC_FOLDER, "Find in folder", true, false).clicked) ui_cmd(UC_CODER_FOLDER, t);
        if (ui_button(BARE_ID("ct_symbol"), IC_LIST, "Go to symbol", text, false).clicked) ui_cmd(UC_CODER_SYMBOL, t);
        tool_sep();
        if (ui_button(BARE_ID("ct_wrap"), W.wrap ? IC_CHECK : 0, "Word wrap", true, false).clicked) ui_cmd(UC_CODER_WRAP, t);
        if (ui_button(BARE_ID("ct_minimap"), W.minimap ? IC_CHECK : 0, "Minimap", true, false).clicked)
            ui_cmd(UC_CODER_MINIMAP, t);
        if (ui_button(BARE_ID("ct_hex"), d && d->hex_on ? IC_CHECK : IC_DOC, "Hex view",
                      d != NULL && d->info.kind != ED_KIND_ONLINE_ONLY, false).clicked)
            ui_cmd(UC_CODER_HEX, t);
    }
}

/* The column of the caret, in characters. */
static int column_of(const BareDoc *doc, BareTextPos p) {
    int n = 0;
    const char *s = bare_doc_line(doc, p.line, &n);
    int col = 1;
    for (int i = 0; i < p.col && i < n; i++) if (((unsigned char)s[i] & 0xC0) != 0x80) col++;
    return col;
}

static void status(EdDoc *d) {
    char text[NAME_MAX_U8 + 256] = "";
    if (d && d->hex_on && d->hex) {
        char size[32];
        size_text(size, sizeof size, ui_hex_size(d->hex));
        snprintf(text, sizeof text, "Hex view  \xC2\xB7  %s  \xC2\xB7  Read-only", size);
    } else if (d && has_text(d)) {
        BareTextPos p = bare_doc_caret(d->doc);
        static const char *const eol[] = { "No line ending", "LF", "CRLF", "CR", "Mixed" };
        const char *enc = d->info.encoding == ED_ENC_UTF8 ? (d->info.bom ? "UTF-8 with BOM" : "UTF-8")
                        : d->info.encoding == ED_ENC_UTF16LE ? "UTF-16 LE"
                        : d->info.encoding == ED_ENC_UTF16BE ? "UTF-16 BE" : "Not UTF-8";
        int k = snprintf(text, sizeof text, "Line %d, column %d  \xC2\xB7  %s  \xC2\xB7  %s  \xC2\xB7  %s  \xC2\xB7  %s: %d",
                         p.line + 1, column_of(d->doc, p), d->lang ? edlang_name(d->lang) : "Plain text", enc,
                         eol[d->info.eol <= ED_EOL_MIXED ? d->info.eol : 0], d->indent.tabs ? "Tabs" : "Spaces",
                         d->indent.width);
        const char *ro = read_only_reason(d->info.read_only);
        if (ro && k > 0 && k < (int)sizeof text) snprintf(text + k, sizeof text - (size_t)k, "  \xC2\xB7  %s", ro);
    }
    bare_row(.id = BARE_ID("coder_status"), .width = BARE_GROW, .height = 28, .pad = { 0, 14, 0, 14 }, .gap = 10,
             .align = BARE_CENTER, .a11y = { .role = BARE_ROLE_STATUS_BAR, .label = "Editor status" }) {
        bare_text(text, .font = app.font, .size = 12, .color = L.muted, .nowrap = true, .ellipsis = true,
                  .shadow = L.text_shadow);
    }
}

static void empty_workspace(void) {
    bare_column(.width = BARE_GROW, .height = BARE_GROW, .align = BARE_CENTER, .justify = BARE_CENTER, .gap = 12,
                .padding = 24) {
        ui_icon(IC_DOC, 30, L.faint);
        bare_text("Select a text file and choose \"Open in editor\", or type :coder and a file name.", .font = app.font,
                  .size = L.font, .color = L.muted, .align = BARE_CENTER, .shadow = L.text_shadow);
    }
}

static void workspace_body(void) {
    EdDoc *d = active_doc();
    doc_tabs();
    bare_box(.width = BARE_GROW, .height = 1, .color = L.hairline);
    tools(d);
    bare_row(.width = BARE_GROW, .height = BARE_GROW, .gap = 8, .pad = { 0, 8, 0, 8 }) {
        if (ui_coder_find_shown()) ui_coder_find_panel();   /* the folder search panel (ui_coder_find.c) */
        bare_column(.width = BARE_GROW, .height = BARE_GROW) {
            if (d) body(d, false);
            else empty_workspace();
        }
    }
    status(d);
    /* Escape in the text gives the focus away (Bare); in the workspace the editor keeps it */
    bool focused = d && d->doc && bare_editor_focused(d->doc);
    if (W.had_focus && !focused && !bare_focused() && bare_key_down(BARE_KEY_ESCAPE) && d && d->doc)
        bare_focus(editor_id(d));
    W.had_focus = focused;
}

void ui_coder_workspace(void) {
    if (!L.liquid) {
        bare_column(.id = BARE_ID("coder_ws"), .width = BARE_GROW, .height = BARE_GROW, .color = L.panel,
                    .a11y = { .role = BARE_ROLE_PANE, .label = "Editor" }) {
            workspace_body();
        }
        return;
    }
    bare_column(.id = BARE_ID("coder_ws"), .width = BARE_GROW, .height = BARE_GROW, .radius = L.radius, .clip = true,
                .glass = L.glass_panel, .color = L.panel, .border = 1, .border_color = L.hairline,
                .shadow = L.float_shadow, .animate = L.panel_anim, .pad = { 6, 4, 4, 4 },
                .a11y = { .role = BARE_ROLE_PANE, .label = "Editor" }) {
        workspace_body();
    }
}

/* ---- the sheets -------------------------------------------------------------------------------------------------- */

bool ui_coder_sheet_open(void) { return S.kind != SHEET_NONE || Y.open || ui_coder_find_sheet_open(); }

static void save_sheet(void);

void ui_coder_sheet(void) {
    /* the review and result sheets of the folder search, the symbol picker, then the save sheets on top */
    if (ui_coder_find_sheet_open()) ui_coder_find_sheet(!S.kind && !Y.open);
    if (Y.open) picker(!S.kind);
    if (S.kind) save_sheet();
}

static void save_sheet(void) {
    EdDoc *d = S.kind == SHEET_WINDOW ? NULL : by_uid(S.doc);
    if (S.kind != SHEET_WINDOW && !d) { S.kind = SHEET_NONE; return; }
    char title[NAME_MAX_U8 + 80];
    const char *b1 = NULL, *b2 = NULL;   /* the first and second buttons; Cancel is always there */
    if (S.kind == SHEET_DOC) {
        snprintf(title, sizeof title, "Save the changes to \"%s\"?", d->name);
        b1 = "Save", b2 = "Don't save";
    } else if (S.kind == SHEET_WINDOW) {
        int n = ui_coder_unsaved();
        if (!n) { S.kind = SHEET_NONE; bare_window_close(); return; }
        if (n == 1) snprintf(title, sizeof title, "1 document has changes that are not saved.");
        else snprintf(title, sizeof title, "%d documents have changes that are not saved.", n);
        b1 = "Save all", b2 = "Don't save";
    } else {
        snprintf(title, sizeof title, "\"%s\" changed on disk after you opened it.", d->name);
        b1 = "Overwrite";
    }
    int pressed = 0;   /* 1, 2, 3: Cancel */
    if (esc_now) pressed = 3;   /* also when a button has the focus (Bare uses that Escape to remove it) */
    else if (!bare_focused() && bare_key_pressed(BARE_KEY_ENTER) && S.kind != SHEET_CHANGED) pressed = 1;
    bare_stack(.id = BARE_ID("coder_scrim"), .position = BARE_ABSOLUTE, .width = BARE_GROW, .height = BARE_GROW,
               .a11y = { .role = BARE_ROLE_DIALOG, .label = title }, .align = BARE_CENTER,
               .color = BARE_RGBA(0, 0, 0, L.liquid ? 60 : 110)) {
        bare_column(.id = BARE_ID("coder_sheet"), .width = 480, .padding = 22, .gap = 16, .radius = L.liquid ? 26.0f : 8.0f,
                    .glass = L.liquid ? L.glass_menu : (BareGlass){ 0 }, .color = L.liquid ? BARE_CLEAR : L.bar,
                    .border = 1, .border_color = L.hairline, .shadow = L.float_shadow, .animate = L.ui) {
            ui_icon(S.kind == SHEET_CHANGED ? IC_WARN : IC_SAVE, 20, L.accent);
            bare_text(title, .font = app.font, .size = 16, .weight = BARE_SEMIBOLD, .color = L.text,
                      .shadow = L.text_shadow);
            bare_row(.width = BARE_GROW, .gap = 8, .justify = BARE_END) {
                if (b2 && ui_button(BARE_ID("coder_b2"), 0, b2, true, false).clicked) pressed = 2;
                if (ui_button(BARE_ID("coder_cancel"), 0, "Cancel", true, false).clicked) pressed = 3;
                if (ui_button(BARE_ID("coder_b1"), 0, b1, true, S.kind != SHEET_CHANGED).clicked) pressed = 1;
            }
        }
    }
    if (!pressed) return;
    int kind = S.kind, then = S.then;
    S.kind = SHEET_NONE;
    W.focus_next = W.shown;     /* the editor of the workspace gets the focus again */
    if (pressed == 3) return;   /* Cancel: the changes stay */
    if (kind == SHEET_DOC) {
        if (pressed == 2) close_doc(d);
        else if (save_doc(d, false, THEN_CLOSE) == SAVE_DONE) close_doc(d);
    } else if (kind == SHEET_WINDOW) {
        if (pressed == 2) bare_window_close();
        else save_all_then_close();
    } else {   /* Overwrite */
        if (save_doc(d, true, then) != SAVE_DONE) return;
        if (then == THEN_CLOSE) close_doc(d);
        else if (then == THEN_WINDOW) save_all_then_close();
    }
}
