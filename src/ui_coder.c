/* ui_coder.c: the code editor (docs/plans/m10-code-editor.md, sections 2.7 to 2.9).
 *
 * This file owns the open documents. Each document (EdDoc) has its path, its BareDoc, the data of the file on disk
 * (EdFileInfo), its syntax (EdSyntax) and its load ticket. The editor core in src/ed/ reads and writes the files;
 * this file only draws and asks.
 *
 * Two places show a document:
 *  - The preview pane: the file that has the focus in the file list (docs/plans/m10-preview-all-text.md). The
 *    content decides: a sniff reads the first 16 KB on the loader thread, and every text file shows the editor. The
 *    name only decides what shows during the sniff: the empty editor frame for a name that is probably text, the
 *    blank pane for an unknown name (the classic preview after 150 ms), and the classic preview at once for a name
 *    that is always binary. A cache keeps the verdicts, and a prefetch sniffs the two neighbours of the focus entry.
 *    The load starts 120 ms after the focus change. A preview document without changes is freed when the focus
 *    moves. A preview document with changes moves into the workspace, and a toast says so. It is never dropped and
 *    never saved automatically. A file that the full load finds is binary goes back to the classic preview.
 *  - The workspace (the Editor tab): a flag, not a Tab. When it is shown, ui_main draws it in place of the folder,
 *    and the preview pane draws nothing. active_tab() stays the folder tab below it.
 *
 * Three guards keep changes that are not saved: the close of a document, the close of the window (main.c turns the
 * close guard of Bare on), and the focus that leaves the preview. Every save goes through edfile_save_text.
 *
 * External changes (docs/plans/m10-safe-saving.md, section 2.6): an EdWatch has a key (the uid) for each document
 * with a path. When the identity, the size or the written time on the disk is not the same as info.disk, a check
 * load reads the file (check_ticket). The same hash only updates info.disk (this covers the editor's own saves). A
 * document without changes shows the new text (one undo step). A document with changes shows the change bar. A
 * deleted file shows the deleted bar, and a renamed or moved file shows the moved bar. A Compare document is a
 * read-only document with a unified diff: it has no path, no watch and no save.
 *
 * Large files (section 2.7): a file that is larger than 16 MB or that has a line longer than 32 KB opens in the
 * large-file view (ui_bigtext.c), never in a BareDoc. The preview pane shows the lines of the view, without its
 * tools. "Open in editor" moves the document with the same view into the workspace. A change on disk shows the
 * change bar with Reload only; Reload reads the file again with a new index.
 *
 * Changed lines (docs/plans/m28-ui-upgrade.md): each document has an EdMarks (ed/edmarks.h). Its base is the file in
 * the last commit, which marks_frame reads with git, or else the text at the open. Bare draws the marks at the line
 * numbers, in the minimap and in the overview strip, in the workspace and in the preview pane. */
#include "ui_coder.h"
#include "ui_term.h"
#include "ui_commands.h"
#include "db.h"
#include "facts.h"
#include "ed/edbig.h"
#include "ed/eddiff.h"
#include "ed/edwatch.h"
#include "ed/edfile.h"
#include "ed/edmarks.h"
#include "ed/edsearch.h"
#include "ed/edsyntax.h"
#include "git.h"
#include "ui_git.h"
#include "plat/plat_ui.h"
#include "pics.h"
#include "ui_pics.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define IC_SAVE 0xE74E
#define PREVIEW_DELAY 0.12          /* seconds after the focus change: then the load of a text file starts */
#define PREVIEW_BLANK 0.15          /* seconds: an unknown name shows the blank pane at most this long during its sniff */
#define PREVIEW_OPENING 0.3         /* seconds after the focus change: then "Opening" shows on the empty editor */
#define PREFETCH_MAX 2              /* sniffs of the neighbours of the focus entry in work, at most */
#define PREVIEW_W ui_edge_w(UI_EDGE_PREVIEW)   /* the width of the preview pane (ui_panels.c, ui_edges.c) */

/* The part of EdFileInfo that the user can change in the status line. */
typedef struct EdFormat {
    EdEncoding enc;
    uint32_t code_page;
    bool bom;
    EdEol eol;
} EdFormat;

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
    bool go_utf16;                  /* go_col and go_len are UTF-16 units */
    bool hex_on;                    /* the workspace shows the hex view of the file */
    bool hex_tried;                 /* a binary large file opened the hex view by itself one time */
    UiHex *hex;
    UiBig *big;                     /* the large-file view (ED_KIND_TOO_LARGE, ED_KIND_LARGE_LINE), in the workspace */
    bool big_failed;                /* the large-file view could not start (no memory) */
    double opened_at;               /* bare_time() when the document opened, or came into the workspace */
    EdEolMap *map;                  /* the line endings of a file with mixed endings (owned), else NULL */
    bool format_changed;            /* the encoding or the line endings differ from the file on disk */
    EdFormat fmt0;                  /* the format of the file on disk: the last read or save */
    EdEncoding enc_as;              /* a reopen forced this encoding (ED_ENC_UNKNOWN: find it) */
    bool compare;                   /* a Compare document: no path, no watch, no save */
    uint32_t compare_of;            /* a Compare document: the uid of its document */
    bool watched;                   /* the watch has a key (uid) for this document */
    uint64_t check_ticket;          /* a check load in work (0: none) */
    int check_want;                 /* CHECK_*: what the check load is for */
    EdLoad *disk;                   /* BAR_CHANGED: the file on disk, for Reload and Compare (owned) */
    int bar;                        /* BAR_*: the bar above the editor */
    wchar_t *moved_to;              /* BAR_MOVED: the new path (heap) */
    double last_reload;             /* bare_time() of the last reload from the disk */
    bool recheck;                   /* the rate limit held a check load until recheck_at */
    double recheck_at;
    int check_tries;                /* automatic check loads that failed after the last new state from the watch */
    bool close_req;                 /* the Close button of a bar: ui_coder_frame closes the document (not the bar) */
    EdMarks *marks;                 /* the changed lines (NULL: a comparison, or no memory) */
    char commit[65];                /* the commit that marks_frame asked for ("" none) */
    uint64_t commit_ticket;         /* the git query in work (0: none) */
    uint32_t changes;               /* goes up with each change of the text or of the format */
    bool fresh;                     /* the text was never saved, also when Bare tells no change (a recovered text) */
    EdRecord *restore;              /* the unsaved text of a run that ended: it comes on top of the file (owned) */
} EdDoc;

/* What a check load is for, and the bars above the editor. */
enum { CHECK_AUTO, CHECK_RELOAD, CHECK_COMPARE };
enum { BAR_NONE, BAR_CHANGED, BAR_GONE, BAR_MOVED };
#define RO_COMPARE 0x10000u         /* info.read_only of a Compare document (not an ED_RO_ bit) */
#define RELOAD_GAP 1.0              /* seconds: a file that changes many times reloads at most this often */
#define CHECK_GAP  2.0              /* seconds between two checks of all keys (no activation signal in Bare) */
#define RETRY_GAP  1.0              /* seconds: the first new try of an automatic check load that failed */
#define RETRY_MAX  30.0             /* seconds: each try waits two times longer, up to this gap */

/* The workspace. */
static struct {
    EdLoader *loader;
    EdWatch *watch;                 /* the external changes of the files of the documents */
    double last_check;              /* bare_time() of the last edwatch_check_all */
    bool was_active;                /* the window was active in the last frame */
    EdDoc **docs;
    int count, cap, active;
    bool shown;
    bool focus_next;                /* give the focus to the editor when it is drawn */
    bool had_focus;                 /* the workspace editor had the focus in the last frame */
    bool wrap, minimap, changes;    /* coder.wrap, coder.minimap, coder.changes */
    uint32_t next_uid;
    uint32_t other;                 /* the document next to the active one (0: none) */
    uint32_t was;                   /* the active document of the last frame */
    bool other_left;                /* it is at the left */
    bool arrows;                    /* Up and Down are bound for the editor now */
    bool discard;                   /* the user closes the window and does not want the changes */
} W;

/* The preview. The name classes, the verdicts of the content and what the pane draws (PM_*). */
enum { NAME_UNKNOWN, NAME_TEXT, NAME_BINARY };
enum { V_PENDING, V_TEXT, V_BINARY };
enum { PM_EDITOR, PM_BLANK };
static struct {
    bool on;                        /* the focus entry is a file that can show the editor */
    const Tab *tab;                 /* the focus entry: its tab and its id */
    uint64_t eid;
    wchar_t path[ADDR_MAX];         /* the candidate file ("" none, or an archive entry whose copy is not there yet) */
    char name[NAME_MAX_U8];
    uint64_t size, mtime;
    uint32_t flags;                 /* ED_LOAD_* */
    double since;                   /* when the focus came to it */
    int cls;                        /* NAME_*: the class of its name */
    int verdict;                    /* V_*: the content of the file */
    uint64_t key;                   /* the key of the file in the sniff cache (0: none) */
    uint64_t sniff;                 /* the ticket of the sniff of the file (0: none) */
    double sniff_since;             /* when the sniff started */
    struct { uint64_t ticket, key; } pre[PREFETCH_MAX];   /* the sniffs of the neighbours */
    bool prefetched;                /* the prefetch for the focus entry started */
    int mode;                       /* PM_*: what ui_coder_preview_draw draws */
    bool dropped;                   /* show the classic preview until the focus moves */
    EdDoc *doc;
    bool owned;                     /* doc is the preview's own (else a workspace document) */
    bool drawn;                     /* the preview editor was drawn in the last frame */
} P;

/* The sheets. */
enum { SHEET_NONE, SHEET_DOC, SHEET_WINDOW, SHEET_CHANGED, SHEET_GONE, SHEET_ENCODING };
enum { THEN_NONE, THEN_CLOSE, THEN_WINDOW, THEN_ALL, THEN_RUN };
static struct {
    int kind;
    uint32_t doc;                   /* SHEET_DOC and SHEET_CHANGED */
    int then;                       /* SHEET_CHANGED, SHEET_GONE, SHEET_ENCODING: what continues after the save */
    int bad_line, bad_col;          /* SHEET_ENCODING: the first character that the encoding cannot store (from 0) */
    wchar_t *to;                    /* SHEET_ENCODING of a Save as: the new file (heap), else NULL */
} S;

/* The menus of the status line (encoding, line endings). They open at the button, over the status line. */
enum { MENU_C_NONE, MENU_C_ENCODING, MENU_C_EOL };
static struct {
    int kind;
    uint32_t doc;
    int frames;                     /* frames since it opened */
    int hot;                        /* the item with the keyboard focus */
    float h;                        /* the height of the menu in the last frame */
    uint32_t seq;                   /* each opening is a new element, so that it springs out of its button */
    BareRect enc_at, eol_at;        /* the buttons in the last frame */
} M;

/* The find bar's regular expressions (one EdRegex, on the UI thread). */
static struct {
    char query[512];
    int flags;
    EdRegex *re;
    bool tried;                     /* query and flags were compiled */
    char err[320];
    bool slow, told;
    bool replacing;                 /* the search of a replace (BARE_FIND_REPLACING) */
    char sub_err[256];              /* the reason of the first replacement that failed in this replace ("" none) */
    bool sub_failed;
    char failed[400];               /* the text of f_failed */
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
    bool reading;                   /* the parse is not complete: the list shows "Reading the symbols…" */
    EdSymbolScan *scan;             /* the collection of the symbols over several frames (NULL: not started) */
    int raw;                        /* the symbols in all that the scan collected */
    uint64_t until;                 /* plat_ticks_ms: the end of the wait for the parse */
} Y;

/* Escape: Bare uses the first Escape to remove the focus from a control, so bare_key_pressed does not always see
 * it. The edge of the key does. */
static bool esc_now, esc_prev;

static const char *const NO_DOC = "Open a file in the editor first.";
static const char *const NO_FILE = "Save the document first. It has no file yet.";

/* ---- documents ------------------------------------------------------------------------------------------------- */

static int text_count(void *user) { return bare_doc_lines(((EdDoc *)user)->doc); }
static const char *text_line(void *user, int line, int *len) { return bare_doc_line(((EdDoc *)user)->doc, line, len); }

/* A change of the text, or of the encoding or the line endings. All the guards use this. */
static bool modified(const EdDoc *d) { return d && d->doc && (bare_doc_modified(d->doc) || d->format_changed || d->fresh); }

/* A new document: it has no file. */
static bool untitled(const EdDoc *d) { return d && !d->compare && !d->path[0]; }

static EdFormat format_of(const EdFileInfo *i) { return (EdFormat){ i->encoding, i->code_page, i->bom, i->eol }; }

static bool format_same(EdFormat a, EdFormat b) {
    return a.enc == b.enc && a.code_page == b.code_page && a.bom == b.bom && a.eol == b.eol;
}

/* Sets format_changed from the format now and the format of the file on disk. */
static void format_update(EdDoc *d) {
    d->format_changed = !format_same(format_of(&d->info), d->fmt0);
    d->changes++;
}
static bool has_text(const EdDoc *d) { return d && d->loaded && d->doc && d->info.kind == ED_KIND_TEXT; }
/* A file for the large-file view: larger than 16 MB, or with a line longer than 32 KB. */
static bool is_big(const EdDoc *d) {
    return d && d->loaded && !d->compare && (d->info.kind == ED_KIND_TOO_LARGE || d->info.kind == ED_KIND_LARGE_LINE);
}

static void wake(void *user) { (void)user; bare_wake(); }

static void request(EdDoc *d) {
    wchar_t api[ADDR_MAX];
    path_for_api(api, ADDR_MAX, d->path);
    d->ticket = !W.loader ? 0
              : d->enc_as == ED_ENC_UNKNOWN ? edload_request(W.loader, api, d->load_flags)
              : edload_request_as(W.loader, api, d->load_flags, d->enc_as);
    if (!d->ticket) {
        d->loaded = true;
        d->info.kind = ED_KIND_ERROR;
        d->err = PLAT_ERR_NOT_ENOUGH_MEMORY;
    }
}

static EdDoc *doc_make(const wchar_t *path, const char *name, uint32_t flags) {
    EdDoc *d = calloc(1, sizeof *d);
    if (!d) return NULL;
    d->path = w_dup(path);
    if (!d->path) { free(d); return NULL; }
    d->uid = ++W.next_uid;
    if (name && name[0]) snprintf(d->name, sizeof d->name, "%s", name);
    else u8_from_w(d->name, sizeof d->name, path_leaf(path), -1);
    snprintf(d->label, sizeof d->label, "Text of \"%s\"", d->name);
    d->load_flags = flags;
    d->opened_at = bare_time();
    d->enc_as = ED_ENC_UNKNOWN;
    d->text = (EdText){ d, text_count, text_line };
    d->indent = (EdIndent){ false, 4 };
    return d;
}

static EdDoc *doc_new(const wchar_t *path, const char *name, uint32_t flags) {
    EdDoc *d = doc_make(path, name, flags);
    if (d) request(d);
    return d;
}

/* Stops the check load and removes the change bar and its data. */
static void check_stop(EdDoc *d) {
    if (d->check_ticket && W.loader) edload_cancel(W.loader, d->check_ticket);
    d->check_ticket = 0;
    d->recheck = false;
    edload_free(d->disk);
    d->disk = NULL;
    free(d->moved_to);
    d->moved_to = NULL;
    d->bar = BAR_NONE;
}

/* Frees the changed lines. The next text of the document starts new ones. */
static void marks_stop(EdDoc *d) {
    if (d->commit_ticket) git_query_forget(d->commit_ticket);
    d->commit_ticket = 0;
    d->commit[0] = 0;
    edmarks_free(d->marks);
    d->marks = NULL;
}

static void doc_free(EdDoc *d) {
    if (!d) return;
    marks_stop(d);
    if (d->ticket && W.loader) edload_cancel(W.loader, d->ticket);
    if (d->watched) edwatch_set(W.watch, d->uid, NULL);
    check_stop(d);
    if (d->doc) {
        bare_doc_watch(d->doc, NULL, NULL);
        bare_doc_free(d->doc);
    }
    edsyntax_free(d->syn);
    ui_hex_free(d->hex);
    ui_big_free(d->big);   /* it stops the worker of the large-file view */
    ed_eolmap_free(d->map);
    edrecord_free(d->restore);
    free(d->path);
    free(d);
}

/* Frees the text of the document and its data from the disk: a new load result follows. */
static void drop_text(EdDoc *d) {
    marks_stop(d);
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
    ui_big_free(d->big);   /* the large-file view opens again with the new file */
    d->big = NULL;
    d->big_failed = false;
    d->hex_tried = false;
    d->loaded = false;
    memset(&d->info, 0, sizeof d->info);
    ed_eolmap_free(d->map);
    d->map = NULL;
    d->format_changed = false;
    d->fresh = false;
    d->err = PLAT_ERR_SUCCESS;
}

/* Reads the file again (a document without changes, after a folder replace changed the file). */
static void reload(EdDoc *d) {
    if (d->ticket && W.loader) edload_cancel(W.loader, d->ticket);
    d->ticket = 0;
    check_stop(d);
    drop_text(d);
    request(d);
}

/* Bare tells each change of the text: the parse and the changed lines follow it. */
static void on_change(void *user, const BareDocChange *c) {
    EdDoc *d = user;
    d->changes++;
    coder_lsp_edited(d->uid, c);
    coder_fold_edited(d->uid, c);
    if (c->reset) edmarks_reset(d->marks, &d->text);
    else edmarks_edit(d->marks, &d->text, c->start.line, c->old_end.line, c->new_end.line);
    if (!d->syn) return;
    if (c->reset) edsyntax_reset(d->syn);
    else edsyntax_edit(d->syn, &d->text, c->start.line, c->start.col, c->old_end.line, c->old_end.col,
                       c->new_end.line, c->new_end.col, c->old_bytes, c->new_bytes);
}

/* The language of the document, from its name and its first line. */
static void set_lang(EdDoc *d) {
    int n = 0;
    const char *first = bare_doc_lines(d->doc) ? bare_doc_line(d->doc, 0, &n) : "";
    char line0[256];
    if (n > (int)sizeof line0 - 1) n = (int)sizeof line0 - 1;
    memcpy(line0, first, (size_t)n);
    line0[n] = 0;
    const EdLang *lang = edlang_for(d->name, line0);
    if (d->syn && lang == d->lang) return;
    edsyntax_free(d->syn);
    d->lang = lang;
    d->syn = edsyntax_new(lang);
    const char *c = edlang_comment(lang);
    if (c) snprintf(d->comment, sizeof d->comment, "%s ", c);
    else d->comment[0] = 0;
}

static void restore_now(EdDoc *d);
static void to_workspace(EdDoc *d);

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
    ed_eolmap_free(d->map);
    d->map = r->map;   /* the document owns the map now */
    r->map = NULL;
    d->changes++;                       /* a server has the text of before */
    d->fmt0 = format_of(&d->info);
    d->format_changed = false;
    set_lang(d);
    bare_doc_watch(d->doc, on_change, d);
    d->marks = edmarks_new(&d->text);
    d->indent = ed_detect_indent(&d->text);
    coder_config_read(d->uid);          /* an .editorconfig file has the last word (ui_coder_format.c) */
    if (d->indent.width < 1) d->indent.width = 4;
}

static bool take(EdDoc *d) {
    if (!d || !d->ticket || !W.loader) return false;
    EdLoad *r = edload_take(W.loader, d->ticket);
    if (!r) return false;
    d->ticket = 0;
    adopt(d, r);
    edload_free(r);
    restore_now(d);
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
    return a->path[0] && b->path[0] && plat_path_cmp(a->path, b->path) == 0;
}

static int doc_index(const EdDoc *d) {
    for (int i = 0; i < W.count; i++) if (W.docs[i] == d) return i;
    return -1;
}

static int find_path(const wchar_t *path) {
    for (int i = 0; i < W.count; i++) if (!plat_path_cmp(W.docs[i]->path, path)) return i;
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
    P.doc->opened_at = bare_time();
    if (toast) app_toast("\"%s\" has unsaved changes. It stays open in the editor.", P.doc->name);
}

/* The focus left the file of the preview. The sniff of the file stops. */
static void preview_leave(void) {
    if (P.sniff && W.loader) edload_cancel(W.loader, P.sniff);
    P.sniff = 0;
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
BareColor coder_card_color(void) {
    BareColor c = surface();
    c.a = 255;
    return c;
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

/* The colours of a Compare document: "-" lines (the file on disk), "+" lines (the editor) and "@@" headers. Each
 * colour has a contrast of 4.5:1 or more on the surfaces of the editor. High contrast: the text colour, the "-"
 * lines struck through and the headers bold. */
static int compare_spans(const BareDoc *doc, int line, BareHighlight *out) {
    int n = 0;
    const char *s = bare_doc_line(doc, line, &n);
    if (n <= 0) return 0;
    bool head = line < 2 && n >= 3 && (!strncmp(s, "---", 3) || !strncmp(s, "+++", 3));
    char c = head ? 'h' : s[0];
    if (c != '-' && c != '+' && c != '@' && c != 'h') return 0;
    BareHighlight h = { .start = 0, .end = n };
    if (app.high_contrast) {
        if (c == '-') h.strike = true;
        else if (c == '@' || c == 'h') h.weight = BARE_BOLD;
        else return 0;
    } else if (c == '-') {
        h.color = L.dark ? BARE_RGB(245, 140, 140) : BARE_RGB(170, 30, 30);
        h.background = L.dark ? BARE_RGBA(240, 80, 80, 36) : BARE_RGBA(220, 40, 40, 24);
    } else if (c == '+') {
        h.color = L.dark ? BARE_RGB(130, 215, 130) : BARE_RGB(0, 110, 0);
        h.background = L.dark ? BARE_RGBA(80, 200, 80, 32) : BARE_RGBA(40, 160, 40, 24);
    } else {
        h.color = L.dark ? BARE_RGB(110, 180, 255) : BARE_RGB(0, 60, 190);
        h.weight = c == 'h' ? BARE_BOLD : 0;
    }
    out[0] = h;
    return 1;
}

static int line_spans(void *user, const BareDoc *doc, int line, BareHighlight *out, int cap) {
    EdDoc *d = user;
    if (d->compare && cap > 0) return compare_spans(doc, line, out);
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
    bool replacing = (flags & BARE_FIND_REPLACING) != 0;
    flags &= ED_FIND_CASE | ED_FIND_WORD | ED_FIND_REGEX;   /* the cache key: without BARE_FIND_REPLACING */
    if (!F.tried || strcmp(query, F.query) != 0 || flags != F.flags) {
        edregex_free(F.re);
        F.re = NULL;
        snprintf(F.query, sizeof F.query, "%s", query);
        F.flags = flags;
        F.tried = true;
        F.slow = F.told = false;
        char why[256] = "";
        F.re = edregex_compile(query, flags, why, sizeof why);
        if (!F.re) snprintf(F.err, sizeof F.err, "The pattern isn't valid: %s", why);
    }
    if (!F.re) return F.err;
    F.replacing = replacing;
    if (replacing) {   /* a replace searches again, with more time; f_failed tells if it is not complete */
        F.slow = F.told = false;
        F.sub_failed = false;
        F.sub_err[0] = 0;
    }
    if (F.slow) return "The pattern is too slow. The search stopped.";
    edregex_clear_stopped(F.re);
    edregex_time_limit(F.re, replacing ? 3000 : 250);   /* one pass through the document */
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
    if (!F.re) return -1;
    /* The time limit is for the search; the anchored match of a replacement at a known match has none. */
    edregex_time_limit(F.re, 0);
    int k = edregex_substitute(F.re, line, len, start, with, out, cap);
    if (k < 0 && !F.sub_failed) {
        F.sub_failed = true;
        if (!edregex_error(F.re, F.sub_err, sizeof F.sub_err)) F.sub_err[0] = 0;
    }
    return k;
}

/* After the search of a replace and its replacement texts: why Bare must replace nothing (NULL: go on). */
static const char *f_failed(void *user) {
    (void)user;
    if (!F.replacing) return NULL;
    if (F.slow) {
        F.told = true;   /* the find bar shows this text: no toast */
        return "The pattern is too slow. Nothing was replaced.";
    }
    if (F.re && edregex_stopped(F.re)) return "The pattern is too slow. Nothing was replaced.";
    if (F.sub_failed) {
        if (F.sub_err[0])
            snprintf(F.failed, sizeof F.failed, "The replacement isn't valid: %s. Nothing was replaced.", F.sub_err);
        else
            snprintf(F.failed, sizeof F.failed, "The replacement isn't valid. Nothing was replaced.");
        return F.failed;
    }
    return NULL;
}

static const BareFinder finder = { NULL, f_prepare, f_match, f_replace, f_failed };

/* ---- saving ---------------------------------------------------------------------------------------------------- */



/* A sheet takes the keys: the editor gives its focus away, so that Enter and Escape come to the sheet. */
static void open_sheet(int kind, uint32_t doc, int then) {
    free(S.to);
    S.to = NULL;
    S.kind = kind;
    S.doc = doc;
    S.then = then;
    bare_focus(0);
}

static const char *read_only_reason(uint32_t ro) {
    if (ro & RO_COMPARE) return "Read-only: this is a comparison, not a file.";
    if (ro & ED_RO_ENCODING) return "Read-only: the editor can't keep the bytes of this file unchanged.";
    if (ro & ED_RO_ATTR) return "Read-only: the file has the read-only attribute.";
    if (ro & ED_RO_LINKS) return "Read-only: the file has more than one hard link.";
    if (ro & ED_RO_COPY) return "Read-only: this is a copy from the archive.";
    return NULL;
}

static const char *save_reason_ro(uint32_t ro) {
    if (ro & RO_COMPARE) return "it is a comparison, not a file";
    if (ro & ED_RO_ENCODING) return "the editor can't keep the bytes of this file unchanged";
    if (ro & ED_RO_COPY) return "it is a copy from the archive";
    return "the file is read-only";
}

static const char *err_reason(PlatErr e, bool write) {
    switch (e) {
    case PLAT_ERR_SHARING_VIOLATION: case PLAT_ERR_LOCK_VIOLATION: return "another app has the file open";
    case PLAT_ERR_ACCESS_DENIED: return "you don't have permission";
    case PLAT_ERR_FILE_NOT_FOUND: case PLAT_ERR_PATH_NOT_FOUND: return "the file was moved or deleted";
    case PLAT_ERR_WRITE_PROTECT: return "the drive is read-only";
    case PLAT_ERR_DISK_FULL: case PLAT_ERR_HANDLE_DISK_FULL: return "the disk is full";
    default: return write ? W_OS " refused the write" : W_OS " refused the read";
    }
}

static void save_failed(const EdDoc *d, const char *reason) {
    app_toast("\"%s\" wasn't saved because %s. The file on disk didn't change.", d->name, reason);
}

static bool formatted_now;             /* the save after the format of a language server */

/* Saves one document. force: "Overwrite" after "changed on disk", or "Save again" after "no longer on the disk"
 * (this writes also a document without changes). then: what continues after Overwrite. */
static int save_doc(EdDoc *d, bool force, int then) {
    if (!has_text(d)) { app_toast("%s", NO_DOC); return SAVE_FAILED; }
    if (untitled(d)) { coder_saveas_open(d->uid, then); return SAVE_ASKED; }
    if (d->info.read_only) { save_failed(d, save_reason_ro(d->info.read_only)); return SAVE_FAILED; }
    char said[NAME_MAX_U8 + 16];
    snprintf(said, sizeof said, "Saved \"%s\".", d->name);
    if (!modified(d) && !force) { bare_announce(said, false); return SAVE_DONE; }
    if (bare_doc_modified(d->doc)) {    /* ui_coder_format.c; a text without changes stays as it is */
        if (!formatted_now && coder_format_first(d->uid, force, then)) return SAVE_ASKED;
        coder_tidy(d->uid);
    }
    wchar_t api[ADDR_MAX];
    path_for_api(api, ADDR_MAX, d->path);
    EdSaveArgs sa = { .text = &d->text, .map = &d->map, .force = force };
    EdSave r = edfile_save_text(api, &d->info, &sa);
    PlatErr err = sa.err;
    switch (r) {
    case ED_SAVE_OK:
        bare_doc_mark_saved(d->doc);
        d->fmt0 = format_of(&d->info);
        d->format_changed = false;
        d->fresh = false;
        check_stop(d);   /* a check load of before the save is out of date; the bars are answered */
        coder_lsp_saved(d->uid);
        coder_fold_saved(d->uid);
        if (!wcscmp(path_leaf(d->path), L".editorconfig"))
            for (int i = 0; i < W.count; i++) coder_config_read(W.docs[i]->uid);
        bare_announce(said, false);
        return SAVE_DONE;
    case ED_SAVE_CHANGED:
        open_sheet(SHEET_CHANGED, d->uid, then);
        return SAVE_ASKED;
    case ED_SAVE_GONE:
        open_sheet(SHEET_GONE, d->uid, then);
        return SAVE_ASKED;
    case ED_SAVE_ENCODING:
        open_sheet(SHEET_ENCODING, d->uid, then);
        S.bad_line = sa.bad_line;
        S.bad_col = sa.bad_col;
        return SAVE_ASKED;
    case ED_SAVE_READ_ONLY: save_failed(d, "the file is read-only"); return SAVE_FAILED;
    case ED_SAVE_TOO_LARGE: save_failed(d, "the text is larger than 16 MB"); return SAVE_FAILED;
    case ED_SAVE_KEPT:
        app_toast("\"%s\" wasn't saved because %s, and the file is gone from the disk. The new text is in "
                  "\"%s.~conq-<numbers>.tmp\" (a long name is cut) in the same folder.", d->name, err_reason(err, true), d->name);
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

/* Writes at most cap paths and returns how many documents have changes: a return above cap asks again with more
 * room. */
int ui_coder_unsaved_paths(const wchar_t **out, int cap) {
    int n = 0;
    for (int i = 0; i < W.count; i++) {
        if (!modified(W.docs[i]) || untitled(W.docs[i])) continue;   /* a new document has no path */
        if (n < cap) out[n] = W.docs[i]->path;
        n++;
    }
    if (P.doc && P.owned && modified(P.doc)) {
        if (n < cap) out[n] = P.doc->path;
        n++;
    }
    return n;
}

void ui_coder_reload(const wchar_t *path) {
    for (int i = 0; i < W.count; i++)
        if (!modified(W.docs[i]) && !plat_path_cmp(W.docs[i]->path, path)) reload(W.docs[i]);
    if (P.doc && P.owned && !modified(P.doc) && !plat_path_cmp(P.doc->path, path)) reload(P.doc);
}

void coder_save_after_format(uint32_t uid, bool force, int then) {
    EdDoc *d = by_uid(uid);
    if (!d) return;
    formatted_now = true;
    int r = save_doc(d, force, then);
    formatted_now = false;
    if (r == SAVE_DONE) coder_saveas_then(uid, then);
}

void coder_set_indent(uint32_t uid, EdIndent in) {
    EdDoc *d = by_uid(uid);
    if (d) d->indent = in;
}

/* Saves each document with changes. A document that needs an answer stops it; the answer continues here (then:
 * THEN_ALL, or THEN_WINDOW of the close-window sheet, which closes the window after the last one). */
static void save_all(int then) {
    S.kind = SHEET_NONE;
    if (P.doc && P.owned && modified(P.doc) && save_doc(P.doc, false, then) != SAVE_DONE) return;
    int saved = 0;
    for (int i = 0; i < W.count; i++) {
        EdDoc *d = W.docs[i];
        if (!modified(d)) continue;
        int r = save_doc(d, false, then);
        if (r == SAVE_ASKED) return;     /* the changed-on-disk sheet; Overwrite continues here */
        if (r == SAVE_FAILED) return;    /* the toast says why; the window stays */
        saved++;
    }
    if (then == THEN_WINDOW) bare_window_close();
    else if (saved) bare_announce("Saved all documents.", false);
}

/* Saves the text of the document to a different path. The document becomes the document of that file. The encoding,
 * the BOM and the line endings stay as the status line shows them. The caller asked about a file that is there. */
int coder_save_to(uint32_t uid, const wchar_t *path, int then) {
    EdDoc *d = by_uid(uid);
    if (!has_text(d)) return SAVE_FAILED;
    if (d->path[0] && !plat_path_cmp(d->path, path) && !(d->info.read_only & ED_RO_COPY)) return save_doc(d, false, then);
    char name[NAME_MAX_U8];
    u8_from_w(name, sizeof name, path_leaf(path), -1);
    int at = find_path(path);
    if (at >= 0 && modified(W.docs[at])) {
        app_toast("\"%s\" has unsaved changes in the editor. Save or close it first.", name);
        return SAVE_FAILED;
    }
    if (bare_doc_modified(d->doc)) coder_tidy(uid);
    wchar_t api[ADDR_MAX];
    path_for_api(api, ADDR_MAX, path);
    EdFileInfo info = d->info;
    memset(&info.disk, 0, sizeof info.disk);
    info.hash = 0;
    info.read_only = 0;
    uint32_t attrs = plat_attrs(api);
    if (attrs != PLAT_ATTR_INVALID) {   /* the save refuses a file that is read-only or has more than one name */
        EdLoad *old = edload_read(api, 0, NULL);
        if (old) {
            info.disk = old->info.disk;
            info.hash = old->info.hash;
            info.read_only = old->info.read_only & (ED_RO_ATTR | ED_RO_LINKS);
        }
        edload_free(old);
        if (info.read_only) { app_toast("\"%s\" wasn't replaced because the file is read-only.", name); return SAVE_FAILED; }
    }
    EdSaveArgs sa = { .text = &d->text, .map = &d->map, .force = true };
    EdSave r = edfile_save_text(api, &info, &sa);
    if (r == ED_SAVE_ENCODING) {
        open_sheet(SHEET_ENCODING, d->uid, then);
        S.bad_line = sa.bad_line;
        S.bad_col = sa.bad_col;
        S.to = w_dup(path);
        return S.to ? SAVE_ASKED : (S.kind = SHEET_NONE, SAVE_FAILED);
    }
    if (r != ED_SAVE_OK) {
        app_toast("\"%s\" wasn't saved because %s.", name, r == ED_SAVE_READ_ONLY ? "the file is read-only"
                  : r == ED_SAVE_TOO_LARGE ? "the text is larger than 16 MB" : err_reason(sa.err, true));
        return SAVE_FAILED;
    }
    wchar_t *own = w_dup(path);
    if (!own) return SAVE_FAILED;
    check_stop(d);
    if (d->watched) edwatch_set(W.watch, d->uid, NULL);
    d->watched = false;
    free(d->path);
    d->path = own;
    snprintf(d->name, sizeof d->name, "%s", name);
    snprintf(d->label, sizeof d->label, "Text of \"%s\"", d->name);
    d->info = info;
    d->info.kind = ED_KIND_TEXT;
    d->load_flags = 0;
    d->compare = false;
    d->compare_of = 0;
    d->enc_as = ED_ENC_UNKNOWN;
    d->fmt0 = format_of(&d->info);
    d->format_changed = d->fresh = false;
    bare_doc_mark_saved(d->doc);
    ui_hex_free(d->hex);
    d->hex = NULL;
    d->hex_on = false;
    set_lang(d);
    marks_stop(d);
    d->marks = edmarks_new(&d->text);
    if (at >= 0 && W.docs[at] != d) close_doc(W.docs[at]);   /* it showed the text of before */
    int i = doc_index(d);
    if (i >= 0) W.active = i;
    char said[NAME_MAX_U8 + 16];
    snprintf(said, sizeof said, "Saved \"%s\".", d->name);
    bare_announce(said, false);
    coder_config_read(uid);
    if (W.shown) W.focus_next = true;
    return SAVE_DONE;
}

/* What continues after the Save as sheet saved a document for a different question. */
void coder_saveas_then(uint32_t uid, int then) {
    EdDoc *d = by_uid(uid);
    if (then == THEN_CLOSE && d) close_doc(d);
    else if (then == THEN_WINDOW || then == THEN_ALL) save_all(then);
    else if (then == THEN_RUN && d) coder_run_file(uid);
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

/* ---- external changes (docs/plans/m10-safe-saving.md, section 2.6) -------------------------------------------- */

static const char *const TOO_DIFFERENT = "The texts are too different to compare here.";

static bool same_disk(const PlatFileInfo *a, const PlatFileInfo *b) {
    return plat_same_file(a, b) && a->size == b->size && a->written == b->written && a->attrs == b->attrs &&
           a->links == b->links;
}

/* The watch gets the key of a document with a path after its first load (not archive copies, not Compare). */
static void watch_sync(EdDoc *d) {
    if (!d || d->watched || !d->loaded || d->compare || !d->path[0] || (d->load_flags & ED_LOAD_COPY) || !W.watch) return;
    wchar_t api[ADDR_MAX];
    path_for_api(api, ADDR_MAX, d->path);
    edwatch_set(W.watch, d->uid, api);
    d->watched = true;
}

static void bar_text(const EdDoc *d, char *out, int cap) {
    if (d->bar == BAR_CHANGED && d->big) {   /* the large-file view has no changes */
        snprintf(out, (size_t)cap, "\"%s\" changed on disk.", d->name);
    } else if (d->bar == BAR_CHANGED) {
        snprintf(out, (size_t)cap, "\"%s\" changed on disk. Your changes aren't saved.", d->name);
    } else if (d->bar == BAR_MOVED) {
        char to[2048];
        u8_from_w(to, sizeof to, d->moved_to ? d->moved_to : L"", -1);
        snprintf(out, (size_t)cap, "\"%s\" was renamed or moved to \"%s\".", d->name, to);
    } else {
        snprintf(out, (size_t)cap, "\"%s\" is no longer on the disk.", d->name);
    }
}

/* Shows a bar and tells it to a screen reader. */
static void bar_set(EdDoc *d, int bar) {
    d->bar = bar;
    char msg[NAME_MAX_U8 + 2200];
    bar_text(d, msg, sizeof msg);
    bare_announce(msg, false);
}

/* Asks the loader for the file on disk. An automatic check of a document without changes waits until RELOAD_GAP
 * after the last reload. A new request replaces an older one (that one can have read an older state). */
static void check_request(EdDoc *d, int want) {
    if (!W.loader || d->compare || untitled(d)) return;
    double now = bare_time();
    if (want == CHECK_AUTO && !modified(d) && d->last_reload > 0 && now - d->last_reload < RELOAD_GAP) {
        d->recheck = true;
        d->recheck_at = d->last_reload + RELOAD_GAP;
        bare_wake_in((float)(d->recheck_at - now) + 0.02f);
        return;
    }
    if (d->check_ticket) {
        if (d->check_want > want) want = d->check_want;
        edload_cancel(W.loader, d->check_ticket);
    }
    d->recheck = false;
    wchar_t api[ADDR_MAX];
    path_for_api(api, ADDR_MAX, d->path);
    d->check_ticket = d->enc_as == ED_ENC_UNKNOWN ? edload_request(W.loader, api, d->load_flags)
                    : edload_request_as(W.loader, api, d->load_flags, d->enc_as);
    d->check_want = want;
    if (!d->check_ticket && want != CHECK_AUTO)
        app_toast("Couldn't read \"%s\" because %s.", d->name, err_reason(PLAT_ERR_NOT_ENOUGH_MEMORY, false));
}

/* Makes the text the same as text (len bytes), as one undo step. False: no memory, and nothing changed. */
static bool put_text(EdDoc *d, const char *text, size_t len) {
    /* Only the part between the same start and the same end changes: the undo step and its selection stay small. */
    int on = 0;
    const char *old = bare_doc_text(d->doc, &on);
    size_t olen = on > 0 ? (size_t)on : 0, nlen = len, pre = 0, suf = 0;
    while (pre < olen && pre < nlen && old[pre] == text[pre]) pre++;
    while (pre > 0 && ((pre < olen && ((uint8_t)old[pre] & 0xC0) == 0x80) || (pre < nlen && ((uint8_t)text[pre] & 0xC0) == 0x80)))
        pre--;   /* a UTF-8 character stays whole */
    while (suf < olen - pre && suf < nlen - pre && old[olen - 1 - suf] == text[nlen - 1 - suf]) suf++;
    while (suf > 0 && ((uint8_t)old[olen - suf] & 0xC0) == 0x80) suf--;
    if (pre < olen || pre < nlen) {
        BareTextPos a = { 0, 0 }, b;
        for (size_t i = 0; i < pre; i++) {
            if (old[i] == '\n') { a.line++; a.col = 0; } else a.col++;
        }
        b = a;
        for (size_t i = pre; i < olen - suf; i++) {
            if (old[i] == '\n') { b.line++; b.col = 0; } else b.col++;
        }
        size_t n = nlen - suf - pre;
        char *part = malloc(n + 1);
        if (!part) return false;
        memcpy(part, text + pre, n);
        part[n] = 0;
        bare_doc_select(d->doc, a, b);
        bare_doc_insert(d->doc, part);
        free(part);
    }
    return true;
}

/* The caret goes to the place, or to the nearest place that the text has. */
static void put_caret(EdDoc *d, BareTextPos c) {
    int lines = bare_doc_lines(d->doc), len = 0;
    if (c.line >= lines) c.line = lines > 0 ? lines - 1 : 0;
    if (c.line < 0) c.line = 0;
    const char *s = bare_doc_line(d->doc, c.line, &len);
    if (c.col > len) c.col = len;
    if (c.col < 0) c.col = 0;
    while (c.col > 0 && c.col < len && ((uint8_t)s[c.col] & 0xC0) == 0x80) c.col--;
    bare_doc_select(d->doc, c, c);
}

/* Shows the text of the file on disk (r: owned; the caller took it from d->disk first). A document with text gets
 * it as one undo step, so Ctrl+Z gives back the text of before. The caret stays on its line, so the view stays
 * where it was when the caret was on the screen. Another document takes the load result as it is. */
static void apply_reload(EdDoc *d, EdLoad *r) {
    bool as_text = d->doc && r->info.kind == ED_KIND_TEXT && r->text && r->len <= (size_t)ED_TEXT_MAX;
    if (as_text && r->info.read_only && modified(d)) {
        /* A read-only document blocks Undo in Bare, so Ctrl+Z could not give back the user's text. Keep the text
         * and the change bar: Compare and Keep my changes still work. */
        app_toast("\"%s\" now opens read-only, so reloading would lose your changes. Your changes stay.", d->name);
        if (d->check_ticket && W.loader) edload_cancel(W.loader, d->check_ticket);
        d->check_ticket = 0;
        d->recheck = false;
        edload_free(d->disk);
        d->disk = r;
        if (d->bar != BAR_CHANGED) bar_set(d, BAR_CHANGED);
        return;
    }
    check_stop(d);
    d->last_reload = bare_time();
    if (!as_text) {
        if (modified(d)) {   /* never drop the user's text: the document stays as it is */
            app_toast("\"%s\" changed on disk, and the editor can't show it as text. Your changes stay.", d->name);
            edload_free(r);
            return;
        }
        drop_text(d);
        adopt(d, r);
        edload_free(r);
        return;
    }
    BareTextPos caret = bare_doc_caret(d->doc);
    if (!put_text(d, r->text, r->len)) {   /* no memory: the change bar stays, with the file on disk for a later Reload */
        d->disk = r;
        d->bar = BAR_CHANGED;
        return;
    }
    bare_doc_mark_saved(d->doc);
    d->info = r->info;
    d->err = r->err;
    ed_eolmap_free(d->map);
    d->map = r->map;   /* the document owns the map now */
    r->map = NULL;
    d->fmt0 = format_of(&d->info);
    d->format_changed = d->fresh = false;
    ui_hex_free(d->hex);   /* the hex view opens again with the new bytes */
    d->hex = NULL;
    put_caret(d, caret);
    edload_free(r);
}

/* ---- new documents, and text of a run that ended ------------------------------------------------------------- */

#ifdef _WIN32
#define NEW_EOL ED_EOL_CRLF
#else
#define NEW_EOL ED_EOL_LF
#endif

/* The workspace has room for one more document, or a toast tells that it has not. */
static bool room(void) {
    if (W.count < ED_DOCS_MAX) return true;
    app_toast("Close a document first. The editor opens 32 documents at most.");
    return false;
}

/* The document gets this text without a read of a file. text NULL: empty. */
static void adopt_text(EdDoc *d, const EdFileInfo *info, const char *text, size_t len) {
    EdLoad l;
    memset(&l, 0, sizeof l);
    l.info = *info;
    l.info.kind = ED_KIND_TEXT;
    char none = 0;
    l.text = text ? (char *)text : &none;
    l.len = len;
    adopt(d, &l);
}

/* A new document in the workspace. name NULL: "Untitled" and a number. */
static EdDoc *doc_blank(const char *name) {
    char free_name[40];
    if (!name) {
        for (int n = 1;; n++) {
            snprintf(free_name, sizeof free_name, "Untitled %d", n);
            bool used = false;
            for (int i = 0; i < W.count && !used; i++) used = !strcmp(W.docs[i]->name, free_name);
            if (!used) break;
        }
        name = free_name;
    }
    EdDoc *d = doc_make(L"", name, 0);
    if (!d) return NULL;
    EdFileInfo info = { .encoding = ED_ENC_UTF8, .eol = NEW_EOL, .new_eol = NEW_EOL };
    adopt_text(d, &info, NULL, 0);
    if (d->doc && docs_add(d)) return d;
    doc_free(d);
    return NULL;
}

/* The unsaved text of a run that ended comes on top of the text of the file, as one undo step. */
static void restore_now(EdDoc *d) {
    EdRecord *r = d->restore;
    if (!r || !d->loaded) return;
    d->restore = NULL;
    if (has_text(d)) {
        bool same = d->info.hash == r->info.hash && d->info.disk.size == r->info.disk.size;
        if (!put_text(d, r->text, r->len)) { d->restore = r; return; }   /* no memory: its file stays */
        d->info.encoding = r->info.encoding;
        d->info.code_page = r->info.code_page;
        d->info.bom = r->info.bom;
        if (r->info.eol != ED_EOL_MIXED) {
            d->info.eol = r->info.eol;
            d->info.new_eol = r->info.new_eol;
        }
        format_update(d);
        if (!same && modified(d)) {   /* the file changed after the crash: the check shows the change bar */
            d->info.disk = r->info.disk;
            d->info.hash = r->info.hash;
            check_request(d, CHECK_AUTO);
        }
    } else {
        bool gone = d->info.kind == ED_KIND_ERROR && d->path[0];
        if (!gone && d->path[0]) {   /* the file has other content now (not text): the text becomes a new document */
            if (d->watched) edwatch_set(W.watch, d->uid, NULL);
            d->watched = false;
            d->path[0] = 0;
        }
        drop_text(d);
        adopt_text(d, &r->info, r->text, r->len);
        if (!d->doc) { d->restore = r; return; }
        d->fresh = true;
        if (gone) bar_set(d, BAR_GONE);
    }
    put_caret(d, (BareTextPos){ r->line, r->col });
    d->changes++;
    coder_recover_restored(d->uid, r);
}

void coder_restore(EdRecord *r) {
    EdDoc *d = NULL;
    int i = r->path[0] ? find_path(r->path) : -1;
    if (i >= 0 && !modified(W.docs[i]) && !W.docs[i]->restore) {
        d = W.docs[i];
    } else if (i < 0 && r->path[0]) {
        d = doc_new(r->path, NULL, 0);
        if (d && !docs_add(d)) { doc_free(d); d = NULL; }
    } else {
        d = doc_blank(r->name);
        if (d) {   /* the text of the record is its first text, so Undo does not make it empty */
            drop_text(d);
            d->loaded = true;
        }
    }
    if (!d) { edrecord_free(r); return; }   /* its file stays for the next start */
    d->restore = r;
    restore_now(d);
}

/* A growing text for the Compare document. */
typedef struct Out { char *s; size_t len, cap; bool failed; } Out;

static void out_add(Out *o, const char *s, size_t n) {
    if (o->failed) return;
    if (o->len + n + 1 > o->cap) {
        size_t cap = o->cap ? o->cap * 2 : 4096;
        while (cap < o->len + n + 1) cap *= 2;
        if (cap > (size_t)ED_TEXT_MAX + 1) cap = (size_t)ED_TEXT_MAX + 1;
        if (o->len + n + 1 > cap) { o->failed = true; return; }
        char *p = realloc(o->s, cap);
        if (!p) { o->failed = true; return; }
        o->s = p;
        o->cap = cap;
    }
    memcpy(o->s + o->len, s, n);
    o->len += n;
    o->s[o->len] = 0;
}

static void out_line(Out *o, char mark, const char *s, int n) {
    out_add(o, &mark, 1);
    out_add(o, s, (size_t)(n > 0 ? n : 0));
    out_add(o, "\n", 1);
}

/* The lines of one side of the comparison. */
typedef struct Side { const char **s; int *n; uint64_t *h; int count; } Side;

static void side_free(Side *x) { free((void *)x->s); free(x->n); free(x->h); }

static bool side_alloc(Side *x, int count) {
    x->count = count;
    x->s = malloc(sizeof *x->s * (size_t)(count ? count : 1));
    x->n = malloc(sizeof *x->n * (size_t)(count ? count : 1));
    x->h = malloc(sizeof *x->h * (size_t)(count ? count : 1));
    return x->s && x->n && x->h;
}

/* A unified diff with three lines of context: "-" the file on disk (a), "+" the editor (b). */
#define CONTEXT 3
static void unified(Out *o, const Side *a, const Side *b, const EdDiffOp *ops, int n) {
    for (int i = 0; i < n;) {
        if (ops[i].kind == ED_DIFF_SAME) { i++; continue; }
        int first = i, last = i;   /* changes with 6 or fewer same lines between them make one hunk */
        while (last + 2 < n && ops[last + 1].an <= 2 * CONTEXT) last += 2;
        int pre = first > 0 ? (ops[first - 1].an < CONTEXT ? ops[first - 1].an : CONTEXT) : 0;
        int post = last + 1 < n ? (ops[last + 1].an < CONTEXT ? ops[last + 1].an : CONTEXT) : 0;
        int a0 = ops[first].a - pre, b0 = ops[first].b - pre;
        int ac = ops[last].a + ops[last].an + post - a0, bc = ops[last].b + ops[last].bn + post - b0;
        char head[96];
        int k = snprintf(head, sizeof head, "@@ -%d,%d +%d,%d @@\n", ac ? a0 + 1 : a0, ac, bc ? b0 + 1 : b0, bc);
        out_add(o, head, (size_t)k);
        for (int x = a0; x < ops[first].a; x++) out_line(o, ' ', a->s[x], a->n[x]);
        for (int j = first; j <= last; j++) {
            const EdDiffOp *p = &ops[j];
            if (p->kind == ED_DIFF_SAME) {
                for (int x = 0; x < p->an; x++) out_line(o, ' ', a->s[p->a + x], a->n[p->a + x]);
            } else {
                for (int x = 0; x < p->an; x++) out_line(o, '-', a->s[p->a + x], a->n[p->a + x]);
                for (int x = 0; x < p->bn; x++) out_line(o, '+', b->s[p->b + x], b->n[p->b + x]);
            }
        }
        int ae = ops[last].a + ops[last].an;
        for (int x = ae; x < ae + post; x++) out_line(o, ' ', a->s[x], a->n[x]);
        i = last + 1;
    }
}

/* Opens a Compare document for d: the file on disk (r) and the text of the editor. */
static void compare_open(EdDoc *d, const EdLoad *r) {
    if (!has_text(d) || r->info.kind != ED_KIND_TEXT || !r->text) { app_toast("%s", TOO_DIFFERENT); return; }
    Side a = { 0 }, b = { 0 };
    int an = 1;
    for (size_t i = 0; i < r->len; i++) an += r->text[i] == '\n';
    bool ok = side_alloc(&a, an) && side_alloc(&b, bare_doc_lines(d->doc));
    for (size_t i = 0, start = 0, k = 0; ok && i <= r->len; i++) {
        if (i < r->len && r->text[i] != '\n') continue;
        a.s[k] = r->text + start;
        a.n[k] = (int)(i - start);
        a.h[k] = ed_hash(ED_HASH_START, a.s[k], (size_t)a.n[k]);
        k++;
        start = i + 1;
    }
    for (int i = 0; ok && i < b.count; i++) {
        b.s[i] = bare_doc_line(d->doc, i, &b.n[i]);
        b.h[i] = ed_hash(ED_HASH_START, b.s[i], (size_t)(b.n[i] > 0 ? b.n[i] : 0));
    }
    EdDiffOp *ops = NULL;
    int n = ok ? eddiff_lines(a.h, a.count, b.h, b.count, &ops) : -1;
    bool any = false;
    for (int i = 0; i < n && !any; i++) any = ops[i].kind == ED_DIFF_CHANGE;
    Out o = { 0 };
    if (any) {
        char head[NAME_MAX_U8 + 32];
        int k = snprintf(head, sizeof head, "--- %s (the file on disk)\n", d->name);
        out_add(&o, head, (size_t)k);
        k = snprintf(head, sizeof head, "+++ %s (the editor)\n", d->name);
        out_add(&o, head, (size_t)k);
        unified(&o, &a, &b, ops, n);
        if (!o.failed && o.len && o.s[o.len - 1] == '\n') o.s[--o.len] = 0;
    }
    free(ops);
    side_free(&a);
    side_free(&b);
    if (n >= 0 && !any) { app_toast("The file on disk and the editor have the same text."); return; }
    if (n < 0 || o.failed || !o.s) { free(o.s); app_toast("%s", TOO_DIFFERENT); return; }
    for (int i = W.count - 1; i >= 0; i--)   /* a new comparison replaces the old one of the same document */
        if (W.docs[i]->compare && W.docs[i]->compare_of == d->uid) close_doc(W.docs[i]);
    if (!room()) { free(o.s); return; }
    EdDoc *c = calloc(1, sizeof *c);
    if (c) c->path = w_dup(L"");
    if (c && c->path) c->doc = bare_doc_create();
    if (!c || !c->doc || !docs_add(c)) {
        doc_free(c);
        free(o.s);
        return;
    }
    c->uid = ++W.next_uid;
    snprintf(c->name, sizeof c->name, "Compare: %s", d->name);
    snprintf(c->label, sizeof c->label, "Text of \"%s\"", c->name);
    c->compare = true;
    c->compare_of = d->uid;
    c->loaded = true;
    c->info.kind = ED_KIND_TEXT;
    c->info.read_only = RO_COMPARE;
    c->info.encoding = ED_ENC_UTF8;
    c->info.eol = c->info.new_eol = ED_EOL_LF;
    c->enc_as = ED_ENC_UNKNOWN;
    c->fmt0 = format_of(&c->info);
    c->text = (EdText){ c, text_count, text_line };
    c->indent = (EdIndent){ false, 4 };
    bare_doc_set_text(c->doc, o.s, (int)o.len);
    free(o.s);
    W.shown = false;
    ui_coder_show(true);
}

/* The result of a check load. */
static void on_check(EdDoc *d, EdLoad *r, int want) {
    if (r->info.kind == ED_KIND_ERROR) {   /* the watch tells when the file is gone */
        if (want != CHECK_AUTO) {
            app_toast("Couldn't read \"%s\" because %s.", d->name, err_reason(r->err, false));
        } else {
            /* For example, the writer still has the file open without read sharing. The watch posts this state one
             * time only, so the check tries again, with a longer gap each time. */
            double gap = RETRY_GAP;
            for (int i = 0; i < d->check_tries && gap < RETRY_MAX; i++) gap *= 2.0;
            if (gap > RETRY_MAX) gap = RETRY_MAX;
            d->check_tries++;
            d->recheck = true;
            d->recheck_at = bare_time() + gap;
            bare_wake_in((float)gap + 0.02f);
        }
        edload_free(r);
        return;
    }
    d->check_tries = 0;
    if (want == CHECK_COMPARE) {
        compare_open(d, r);
        edload_free(r);
        return;
    }
    if (want == CHECK_RELOAD) {
        apply_reload(d, r);
        return;
    }
    bool same = r->info.kind == d->info.kind && r->info.hash == d->info.hash && r->info.disk.size == d->info.disk.size;
    if (same) {   /* the editor's own save, or a write of the same bytes: the identity and the time can be new */
        d->info.disk = r->info.disk;
        /* The attribute and the link count can change with the same bytes (attrib -r): read them again. */
        d->info.read_only = (d->info.read_only & ~(uint32_t)(ED_RO_ATTR | ED_RO_LINKS)) |
                            (r->info.read_only & (ED_RO_ATTR | ED_RO_LINKS));
        if (d->bar == BAR_CHANGED) {
            edload_free(d->disk);
            d->disk = NULL;
            d->bar = BAR_NONE;
        }
        edload_free(r);
        return;
    }
    if (!modified(d)) {
        char msg[NAME_MAX_U8 + 64];
        snprintf(msg, sizeof msg, "\"%s\" changed on disk. The editor shows the new text.", d->name);
        apply_reload(d, r);
        bare_announce(msg, false);
        return;
    }
    edload_free(d->disk);
    d->disk = r;   /* for Reload and Compare */
    if (d->bar != BAR_CHANGED) bar_set(d, BAR_CHANGED);
}

/* A new state of the file of a document. */
static void on_event(EdDoc *d, const EdWatchEvent *e) {
    if (!d || !d->loaded || d->ticket || d->compare) return;   /* a load in work reads the newest state */
    if (e->exists) {
        if (d->bar == BAR_GONE || d->bar == BAR_MOVED) {   /* the file is there again */
            free(d->moved_to);
            d->moved_to = NULL;
            d->bar = BAR_NONE;
        }
        if (same_disk(&e->now, &d->info.disk)) return;
        if (d->big) {   /* the large-file view: Reload reads the file again (a new index); no check load */
            if (d->bar != BAR_CHANGED) bar_set(d, BAR_CHANGED);
            return;
        }
        d->check_tries = 0;
        check_request(d, CHECK_AUTO);
        return;
    }
    if (!has_text(d)) return;   /* a notice or the hex view: nothing to keep */
    if (d->check_ticket && W.loader) edload_cancel(W.loader, d->check_ticket);
    d->check_ticket = 0;
    d->recheck = false;
    edload_free(d->disk);
    d->disk = NULL;
    free(d->moved_to);
    d->moved_to = e->moved_to ? w_dup(e->moved_to) : NULL;
    bar_set(d, d->moved_to ? BAR_MOVED : BAR_GONE);
}

/* The document takes the new path of its file. */
static void use_new_path(EdDoc *d) {
    if (!d->moved_to) return;
    free(d->path);
    d->path = d->moved_to;
    d->moved_to = NULL;
    u8_from_w(d->name, sizeof d->name, path_leaf(d->path), -1);
    snprintf(d->label, sizeof d->label, "Text of \"%s\"", d->name);
    if (W.watch) {
        wchar_t api[ADDR_MAX];
        path_for_api(api, ADDR_MAX, d->path);
        edwatch_set(W.watch, d->uid, api);
        d->watched = true;
    }
    d->bar = BAR_NONE;
    ui_hex_free(d->hex);   /* it has the old path */
    d->hex = NULL;
    if (has_text(d)) set_lang(d);
    coder_config_read(d->uid);
}

/* A button of a bar: 0, 1 or 2 from the left. */
static void bar_act(EdDoc *d, int k) {
    int bar = d->bar;
    if (bar == BAR_CHANGED && d->disk) {
        if (k == 0) {
            compare_open(d, d->disk);
        } else if (k == 1) {
            EdLoad *r = d->disk;
            d->disk = NULL;
            apply_reload(d, r);
        } else {   /* Keep my changes: the next save writes without the changed-on-disk sheet; the map stays */
            d->info.disk = d->disk->info.disk;
            d->info.hash = d->disk->info.hash;
            edload_free(d->disk);
            d->disk = NULL;
            d->bar = BAR_NONE;
        }
    } else if (bar == BAR_CHANGED && d->big) {   /* the large-file view: Reload only */
        if (k == 0) reload(d);
    } else if (bar == BAR_GONE) {
        if (k == 0) save_doc(d, true, THEN_NONE);   /* makes the file again at the same path */
        else { d->close_req = true; bare_wake(); }  /* the frame draws d after the bar: ui_coder_frame closes it */
    } else if (bar == BAR_MOVED) {
        if (k == 0) use_new_path(d);
        else { free(d->moved_to); d->moved_to = NULL; d->bar = BAR_NONE; }
    }
    if (W.shown && by_uid(d->uid)) W.focus_next = true;
}

/* The bar above the editor: a row in the workspace, a compact block in the preview pane. */
static void bar_view(EdDoc *d, bool compact) {
    if (!d || d->bar == BAR_NONE) return;
    char msg[NAME_MAX_U8 + 2200];
    bar_text(d, msg, sizeof msg);
    const char *b[3] = { 0 };
    if (d->bar == BAR_CHANGED && d->big) b[0] = "Reload";
    else if (d->bar == BAR_CHANGED) b[0] = "Compare", b[1] = "Reload", b[2] = "Keep my changes";
    else if (d->bar == BAR_GONE) b[0] = "Save again", b[1] = "Close";
    else b[0] = "Use the new path", b[1] = "Keep the old path";
    static const char *const ids[3] = { "cbar_b0", "cbar_b1", "cbar_b2" };
    int pressed = -1;
    BareColor tint = alpha_of(L.warn, L.dark ? 46 : 40);
    uint32_t key = d->uid * 2u + (compact ? 1u : 0u);
    if (!compact) {
        bare_row(.id = BARE_IDI("coder_bar", key), .width = BARE_GROW, .pad = { 7, 8, 7, 14 }, .gap = 10,
                 .align = BARE_CENTER, .radius = L.liquid ? 12.0f : 4.0f, .color = tint, .border = 1,
                 .border_color = L.hairline, .a11y = { .role = BARE_ROLE_GROUP, .label = msg }, .animate = L.ui) {
            ui_icon(IC_WARN, 16, L.text);
            bare_column(.width = BARE_GROW) {
                bare_text(msg, .font = app.font, .size = L.font, .color = L.text, .shadow = L.text_shadow);
            }
            for (int k = 0; k < 3 && b[k]; k++)
                if (ui_button(BARE_IDI(ids[k], key), 0, b[k], true, false).clicked) pressed = k;
        }
    } else {
        bare_column(.id = BARE_IDI("coder_bar", key), .width = BARE_GROW, .padding = 10, .gap = 8,
                    .radius = L.liquid ? 12.0f : 4.0f, .color = tint, .border = 1, .border_color = L.hairline,
                    .a11y = { .role = BARE_ROLE_GROUP, .label = msg }, .animate = L.ui) {
            bare_row(.width = BARE_GROW, .gap = 8) {
                ui_icon(IC_WARN, 14, L.text);
                bare_column(.width = BARE_GROW) {
                    bare_text(msg, .font = app.font, .size = 12, .color = L.text, .shadow = L.text_shadow);
                }
            }
            /* the buttons in rows that fit the pane: a button is about 7.5 pixels a character and 28 more */
            for (int k = 0; k < 3 && b[k];) {
                bare_row(.width = BARE_GROW, .gap = 4) {
                    float used = 0;
                    do {
                        used += 28.0f + 7.5f * (float)strlen(b[k]);
                        if (ui_button(BARE_IDI(ids[k], key), 0, b[k], true, false).clicked) pressed = k;
                        k++;
                    } while (k < 3 && b[k] && used + 28.0f + 7.5f * (float)strlen(b[k]) <= PREVIEW_W - 60.0f);
                }
            }
        }
    }
    if (pressed >= 0) bar_act(d, pressed);
}

/* ---- opening ----------------------------------------------------------------------------------------------------- */

bool ui_coder_text_focused(void) { return W.arrows; }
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
    if (a == PLAT_ATTR_INVALID) { app_toast("Can't find \"%s\".", name); return false; }
    if (a & PLAT_ATTR_DIRECTORY) { app_toast("Name a file to open it in the editor."); return false; }
    int i = find_path(path);
    if (i >= 0) {
        W.active = i;
    } else if (P.doc && P.owned && !plat_path_cmp(P.doc->path, path)) {
        preview_to_workspace(false);
    } else {
        if (!room()) return false;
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
    d->go_utf16 = false;
    d->go_line = line;
    d->go_col = col;
    d->go_len = len;
    return true;
}

/* ---- places to go to, and back (the language servers) ---- */
#define BACK_MAX 50
static EdDoc *visible(void);
static EdDoc *split_other(void);
static bool split_toggle(void);
static struct { wchar_t *path; uint32_t uid; BareTextPos at; } jumps[BACK_MAX];
static int backs;

void coder_mark_place(void) {
    EdDoc *d = visible();
    if (!has_text(d)) return;
    if (backs == BACK_MAX) {
        free(jumps[0].path);
        memmove(jumps, jumps + 1, sizeof jumps[0] * (BACK_MAX - 1));
        backs--;
    }
    jumps[backs].path = w_dup(d->path);
    jumps[backs].uid = d->uid;
    jumps[backs++].at = bare_doc_caret(d->doc);
}

void coder_go(uint32_t uid, int line, int col, int len) {
    EdDoc *d = by_uid(uid);
    if (!d) return;
    coder_show(uid);
    d->go = true;
    d->go_utf16 = false;
    d->go_line = line;
    d->go_col = col;
    d->go_len = len;
    bare_wake();
}

void coder_go_path(const wchar_t *path, int line, int col, int len, bool utf16) {
    if (!ui_coder_open_at(path, line, col, len)) return;
    int i = find_path(path);
    if (i >= 0) W.docs[i]->go_utf16 = utf16;
}

bool coder_back(void) {
    while (backs) {
        backs--;
        wchar_t *path = jumps[backs].path;
        BareTextPos at = jumps[backs].at;
        uint32_t uid = jumps[backs].uid;
        jumps[backs].path = NULL;
        bool ok = true;
        if (by_uid(uid)) coder_go(uid, at.line, at.col, 0);
        else if (path && path[0]) coder_go_path(path, at.line, at.col, 0, false);
        else ok = false;
        free(path);
        if (ok) return true;
    }
    return false;
}

static void big_start(EdDoc *d);

/* Selects the place that ui_coder_open_at asked for, when the text is there. */
static void go_now(EdDoc *d) {
    if (!d->go || !d->loaded) return;
    if (is_big(d)) {
        if (d != active_doc() || !W.shown) return;      /* it takes the focus */
        big_start(d);
        if (d->big) ui_big_go(d->big, d->go_line > 0 ? (uint64_t)d->go_line : 0);
    }
    d->go = false;
    if (!has_text(d)) return;
    int lines = bare_doc_lines(d->doc), n = 0;
    int line = d->go_line < 0 ? 0 : d->go_line >= lines ? lines - 1 : d->go_line;
    if (line < 0) return;
    const char *text = bare_doc_line(d->doc, line, &n);
    if (d->go_utf16) {                  /* the units of a language server */
        int end = edlsp_bytes(text, n, d->go_col + d->go_len, false);
        d->go_col = edlsp_bytes(text, n, d->go_col, false);
        d->go_len = end - d->go_col;
    }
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
        if (o == d || !same_file(o, d) || modified(d)) continue;   /* never drop changes (a recovered text) */
        bool was_active = active_doc() == d;
        if (d->go) {                    /* the place that waits for the text */
            o->go = true;
            o->go_utf16 = d->go_utf16;
            o->go_line = d->go_line;
            o->go_col = d->go_col;
            o->go_len = d->go_len;
        }
        close_doc(d);
        if (was_active) W.active = doc_index(o);
        return;
    }
}

/* ---- what the other files of the editor see (ui_coder.h) ------------------------------------------------------- */

static bool view_of(const EdDoc *d, CoderDoc *o) {
    if (!d) return false;
    *o = (CoderDoc){ .uid = d->uid, .path = d->path, .name = d->name, .doc = has_text(d) ? d->doc : NULL, .text = d->text,
                     .syn = d->syn, .lang = d->lang, .indent = d->indent, .info = d->info, .changes = d->changes,
                     .loaded = d->loaded && !d->restore, .modified = modified(d), .read_only = d->info.read_only != 0,
                     .compare = d->compare, .copy = (d->load_flags & ED_LOAD_COPY) != 0, .untitled = untitled(d),
                     .preview = d == P.doc && P.owned, .id = editor_id(d) };
    return true;
}
int coder_count(void) { return W.count + (P.doc && P.owned ? 1 : 0); }
bool coder_at(int i, CoderDoc *o) { return view_of(i >= 0 && i < W.count ? W.docs[i] : i == W.count && P.owned ? P.doc : NULL, o); }
bool coder_doc(uint32_t uid, CoderDoc *o) { return view_of(by_uid(uid), o); }
bool coder_current(CoderDoc *o) { return view_of(current(), o); }
bool coder_find(const wchar_t *path, CoderDoc *o) {
    int i = find_path(path);
    if (i >= 0) return view_of(W.docs[i], o);
    return P.doc && P.owned && !plat_path_cmp(P.doc->path, path) && view_of(P.doc, o);
}
bool coder_put_text(uint32_t uid, const char *text, size_t len) {
    EdDoc *d = by_uid(uid);
    if (!has_text(d) || len > (size_t)ED_TEXT_MAX) return false;
    BareTextPos c = bare_doc_caret(d->doc);
    if (!put_text(d, text, len)) return false;
    put_caret(d, c);
    return true;
}
void coder_focus_text(void) {
    if (W.shown) W.focus_next = true;
    else ui_coder_focus();
}
void coder_show(uint32_t uid) {
    EdDoc *d = by_uid(uid);
    if (d) to_workspace(d);
}
bool coder_escape(void) { return esc_now; }

/* ---- the frame --------------------------------------------------------------------------------------------------- */

void ui_coder_init(void) {
    W.loader = edload_start(wake, NULL);
    W.watch = edwatch_start(wake, NULL);
    W.wrap = db_get_bool("coder.wrap", false);
    W.minimap = db_get_bool("coder.minimap", true);
    W.changes = db_get_bool("coder.changes", true);
    coder_recover_init();
    coder_fold_init();
    coder_format_init();
    coder_blame_init();
    coder_md_init();
    coder_complete_init();
}

void ui_coder_quit(void) {
    ui_coder_find_quit();   /* the folder search and replace workers end first */
    coder_recover_quit(W.discard);
    coder_complete_quit();
    coder_lists_quit();
    coder_lsp_quit();
    coder_fold_quit();
    coder_format_quit();
    coder_blame_quit();
    coder_md_quit();
    edsyntax_scan_free(Y.scan);
    Y.scan = NULL;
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
    if (W.loader) {   /* the preview's sniffs stop before the loader */
        if (P.sniff) edload_cancel(W.loader, P.sniff);
        for (int i = 0; i < PREFETCH_MAX; i++) if (P.pre[i].ticket) edload_cancel(W.loader, P.pre[i].ticket);
    }
    P.sniff = 0;
    memset(P.pre, 0, sizeof P.pre);
    edwatch_stop(W.watch);
    W.watch = NULL;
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
bool coder_visible(CoderDoc *o) { return view_of(visible(), o); }

/* The rate limit and the result of the check load of one document. */
static void check_frame(EdDoc *d, double now) {
    if (d->recheck && now >= d->recheck_at) check_request(d, CHECK_AUTO);
    if (!d->check_ticket || !W.loader) return;
    EdLoad *r = edload_take(W.loader, d->check_ticket);
    if (!r) return;
    int want = d->check_want;
    d->check_ticket = 0;
    on_check(d, r, want);
}

/* The watch: the keys, the events, the check loads, and a check of all keys. Bare tells no window activation, so
 * the check of all keys runs when the window becomes active (plat_ui_owner), and at most every CHECK_GAP seconds
 * in a frame while a document shows. The watch of the folders finds the changes in the time between. */
static void watch_frame(void) {
    if (!W.watch) return;
    for (int i = 0; i < W.count; i++) watch_sync(W.docs[i]);
    if (P.doc && P.owned) watch_sync(P.doc);
    EdWatchEvent ev[32];
    int n;
    while ((n = edwatch_take(W.watch, ev, 32)) > 0) {
        for (int k = 0; k < n; k++) {
            on_event(by_uid(ev[k].key), &ev[k]);
            free(ev[k].moved_to);
        }
    }
    double now = bare_time();
    for (int i = 0; i < W.count; i++) check_frame(W.docs[i], now);
    if (P.doc && P.owned) check_frame(P.doc, now);
    bool active = plat_ui_owner() != NULL;
    if (visible() && ((active && !W.was_active) || now - W.last_check >= CHECK_GAP)) {
        edwatch_check_all(W.watch);
        W.last_check = now;
    }
    W.was_active = active;
}

/* The changed lines of the document on the screen: asks git for the file in the last commit, again after each new
 * commit, and runs the comparison. A file without a commit keeps the text at the open as its base. */
static void marks_frame(EdDoc *d) {
    if (!d || !d->marks || (!W.changes && !coder_blame_on())) return;
    ui_git_tick();                  /* the editor hides the file list, which does this for a folder */
    if (d->commit_ticket) {
        GitOutput out = { 0 };
        bool failed = false;
        if (git_query_take(d->commit_ticket, &out, &failed)) {
            d->commit_ticket = 0;
            bool ok = !failed && !out.code && out.data;
            edmarks_commit(d->marks, ok ? out.data : NULL, ok ? out.len : 0, plat_ansi_code_page());
            if (!ok) git_output_free(&out);
        }
    } else if (d->path && !(d->load_flags & ED_LOAD_COPY) && git_available()) {
        wchar_t folder[ADDR_MAX], root[ADDR_MAX];
        char rel[ADDR_MAX];
        const wchar_t *leaf = path_leaf(d->path);
        if (path_parent(d->path, folder, ADDR_MAX)) {
            const GitStatus *s = git_folder(folder, rel, sizeof rel);
            if (s && s->oid[0] && strcmp(s->oid, d->commit) != 0 && git_root_of(folder, root, ADDR_MAX)) {
                char leaf8[NAME_MAX_U8], spec[ADDR_MAX];
                u8_from_w(leaf8, sizeof leaf8, leaf, -1);
                snprintf(d->commit, sizeof d->commit, "%s", s->oid);
                int k = snprintf(spec, sizeof spec, "%s:%s%s%s", s->oid, rel, rel[0] ? "/" : "", leaf8);
                wchar_t wspec[ADDR_MAX];
                w_from_u8(wspec, ADDR_MAX, spec, -1);
                const wchar_t *args[] = { L"cat-file", L"blob", wspec };
                if (k > 0 && k < (int)sizeof spec) d->commit_ticket = git_query(root, args, 3, ED_TEXT_MAX);
                if (!d->commit_ticket) edmarks_commit(d->marks, NULL, 0, 0);
            }
        }
    }
    if (coder_blame_on() && W.shown && edmarks_from_commit(d->marks) && d->commit[0]) {
        wchar_t folder[ADDR_MAX], root[ADDR_MAX];
        char rel[ADDR_MAX], leaf8[NAME_MAX_U8];
        const GitStatus *s = path_parent(d->path, folder, ADDR_MAX) ? git_folder(folder, rel, sizeof rel) : NULL;
        if (s && git_root_of(folder, root, ADDR_MAX)) {
            size_t k = strlen(rel);
            u8_from_w(leaf8, sizeof leaf8, path_leaf(d->path), -1);
            int nm;
            const EdMark *m = edmarks_get(d->marks, &nm);
            if (k + strlen(leaf8) + 2 < sizeof rel) {
                snprintf(rel + k, sizeof rel - k, "%s%s", k ? "/" : "", leaf8);
                coder_blame_frame(d->uid, m, nm, edmarks_settled(d->marks), root, d->commit, rel);
            }
        }
    }
    int wait = -1;
    if (edmarks_tick(d->marks, plat_ticks_ms(), &wait)) bare_wake();
    if (wait >= 0) bare_wake_in((float)wait / 1000.0f + 0.001f);
}

/* The changed lines that the editor shows now: 0 when the switch is off. */
static int marks_count(const EdDoc *d) {
    int n = 0;
    if (d && W.changes) edmarks_get(d->marks, &n);
    return n;
}

void ui_coder_frame(void) {
    bool down = bare_key_down(BARE_KEY_ESCAPE);
    esc_now = down && !esc_prev;
    esc_prev = down;
    for (int i = 0; i < W.count; i++) {   /* the Close button of a bar in the last frame */
        EdDoc *d = W.docs[i];
        if (!d->close_req) continue;
        d->close_req = false;
        ask_close(d);
        i = -1;   /* the list can change: start again */
    }
    if (P.doc && P.doc->close_req) {
        P.doc->close_req = false;
        ask_close(P.doc);
    }
    for (int i = 0; i < W.count; i++) {
        EdDoc *d = W.docs[i];
        if (take(d)) { dedupe(d); i = -1; }   /* the list can change: start again */
    }
    for (int i = 0; i < W.count; i++) go_now(W.docs[i]);
    coder_recover_frame();
    coder_lsp_frame();
    coder_lists_frame();
    coder_format_frame();
    coder_run_frame();
    ui_coder_find_frame();
    watch_frame();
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
    marks_frame(v);
    bool picker_reads = v && Y.open && Y.reading && Y.doc == v->uid;   /* the picker parses with its own budget */
    if (v && v->syn && v->doc && !picker_reads && edsyntax_work(v->syn, &v->text, 4.0)) bare_wake();
    EdDoc *o = W.shown ? split_other() : NULL;
    if (o && o->syn && has_text(o) && edsyntax_work(o->syn, &o->text, 2.0)) bare_wake();
    /* Up and Down: main.c unbinds them for the single-line fields; the editor and the multi-line fields need them */
    bool arrows = (v && v->doc && bare_editor_focused(v->doc)) || ui_timeline_multiline_focused();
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
    if (!Y.open && Y.scan) {   /* the picker closed while it collected */
        edsyntax_scan_free(Y.scan);
        Y.scan = NULL;
    }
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
    if (c && !s && !a && bare_key_pressed(BARE_KEY_S)) id = UC_CODER_SAVE;
    else if (c && s && !a && bare_key_pressed(BARE_KEY_S)) id = UC_CODER_SAVE_AS;
    else if (W.shown && c && !s && !a && bare_key_pressed(BARE_KEY_N)) id = UC_CODER_NEW;
    else if (c && !s && bare_key_pressed(BARE_KEY_W)) id = UC_CODER_CLOSE;
    else if (c && bare_key_pressed(BARE_KEY_PAGE_DOWN)) id = UC_CODER_NEXT;
    else if (c && bare_key_pressed(BARE_KEY_PAGE_UP)) id = UC_CODER_PREVIOUS;
    else if (c && s && bare_key_pressed(BARE_KEY_F)) id = UC_CODER_FOLDER;
    else if (c && !s && bare_key_pressed(BARE_KEY_F)) id = UC_CODER_FIND;
    else if (c && !s && bare_key_pressed(BARE_KEY_H)) id = UC_CODER_REPLACE;
    else if (c && !s && bare_key_pressed(BARE_KEY_G)) id = UC_CODER_GOTO;
    else if (c && s && bare_key_pressed(BARE_KEY_O)) id = UC_CODER_SYMBOL;
    else if (a && !c && bare_key_pressed(BARE_KEY_Z)) id = UC_CODER_WRAP;
    else if (c && !s && !a && bare_key_pressed(BARE_KEY_SPACE)) id = UC_CODER_COMPLETE;
    else if (c && s && !a && bare_key_pressed(BARE_KEY_SPACE)) id = UC_CODER_HOVER;
    else if (!c && !a && bare_key_pressed(BARE_KEY_F8)) id = s ? UC_CODER_PROBLEM_BACK : UC_CODER_PROBLEM;
    else if (!c && !a && bare_key_pressed(BARE_KEY_F12)) id = s ? UC_CODER_REFERENCES : UC_CODER_DEFINITION;
    else if (c && s && !a && bare_key_pressed(BARE_KEY_LEFT_BRACKET)) id = UC_CODER_FOLD;
    else if (c && s && !a && bare_key_pressed(BARE_KEY_RIGHT_BRACKET)) id = UC_CODER_UNFOLD;
    else if (c && !s && !a && bare_key_pressed(BARE_KEY_BACKSLASH)) id = UC_CODER_SPLIT;
    else if (!c && !s && !a && bare_key_pressed(BARE_KEY_F5)) id = UC_CODER_RUN;
    else if (c && s && !a && bare_key_pressed(BARE_KEY_V)) id = UC_CODER_PREVIEW;
    else if (c && !s && !a && bare_key_pressed(BARE_KEY_F2)) id = UC_CODER_BOOKMARK;
    else if (a && !c && bare_key_pressed(BARE_KEY_F2)) id = s ? UC_CODER_BOOKMARK_BACK : UC_CODER_BOOKMARK_NEXT;
    else if (!c && !a && !s && bare_key_pressed(BARE_KEY_F2)) id = UC_CODER_RENAME;
    else if (a && s && !c && bare_key_pressed(BARE_KEY_F)) id = UC_CODER_FORMAT;
    else if (a && !s && !c && backs && bare_key_pressed(BARE_KEY_LEFT)) id = UC_CODER_BACK;
    else if (a && !c && bare_key_pressed(BARE_KEY_F5)) id = s ? UC_CODER_CHANGE_BACK : UC_CODER_CHANGE;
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

/* The document of the large-file view on the screen of the workspace, else NULL. */
static EdDoc *big_shown(void) {
    EdDoc *d = W.shown ? active_doc() : NULL;
    return d && d->big && !d->hex_on && !ui_big_binary(d->big) ? d : NULL;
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
            app_toast("Couldn't read \"%s\" because %s.", d->name, err_reason(plat_last_error(), false));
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

/* The symbols of the whole tree, one row for a name on a line ("typedef enum Group {...} Group;" gives two). The scan
 * put n symbols in Y.all. */
static void picker_collect(int n) {
    Y.count = 0;
    for (int i = 0; i < n; i++) {
        bool twice = false;
        for (int k = Y.count - 1; k >= 0 && Y.all[k].line == Y.all[i].line && !twice; k--)
            twice = !strcmp(Y.all[k].name, Y.all[i].name);
        if (!twice) Y.all[Y.count++] = Y.all[i];
    }
    Y.nhits = 0;
    Y.seen[0] = 1;   /* differs from any text: rank in the next frame */
    Y.seen[1] = 0;
}

/* The picker opens at once. The symbols need the whole tree: while the parse is not complete, each frame of the
 * picker parses for 8 ms (picker_read) and the list shows "Reading the symbols…". */
static bool picker_open(EdDoc *d) {
    if (!d->syn || edsyntax_too_large(d->syn)) { app_toast("This document has no symbols."); return false; }
    if (!Y.all) Y.all = malloc(sizeof *Y.all * SYM_MAX);
    if (!Y.hits) Y.hits = malloc(sizeof *Y.hits * SYM_MAX);
    if (!Y.all || !Y.hits) return false;
    Y.count = Y.nhits = 0;
    edsyntax_scan_free(Y.scan);
    Y.scan = NULL;
    Y.raw = 0;
    Y.reading = true;
    Y.until = plat_ticks_ms() + 10000;
    bare_wake();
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

/* One frame of the parse, then of the collection of the symbols, for the picker: 8 ms at most in all. False: the
 * picker closed. */
#define PICK_BUDGET 8.0
static bool picker_read(EdDoc *d) {
    if (!d->syn) { picker_close(d); app_toast("This document has no symbols."); return false; }
    uint64_t t0 = plat_perf_counter();
    int step = 1;
    if (!edsyntax_work(d->syn, &d->text, PICK_BUDGET)) {
        double used = (double)(plat_perf_counter() - t0) * 1000.0 / (double)plat_perf_frequency();
        if (used < PICK_BUDGET - 1.0) {   /* else the collection starts in the next frame */
            if (!Y.scan) {
                Y.raw = 0;
                Y.scan = edsyntax_scan_new(d->syn);
                if (!Y.scan) { picker_close(d); app_toast("This document has no symbols."); return false; }
            }
            step = edsyntax_scan_step(Y.scan, d->syn, &d->text, Y.all, SYM_MAX, &Y.raw, PICK_BUDGET - used);
            if (step < 0) {   /* the text changed: parse and collect again */
                edsyntax_scan_free(Y.scan);
                Y.scan = NULL;
            }
            /* The list of all symbols takes some milliseconds to rank and draw: after a full step, it shows in the
             * next frame (the complete scan gives 0 again at once). */
            if (step == 0 && (double)(plat_perf_counter() - t0) * 1000.0 / (double)plat_perf_frequency() > 2.0)
                step = 1;
        }
    }
    if (step != 0) {
        if (plat_ticks_ms() >= Y.until) {
            picker_close(d);
            app_toast("The symbols aren't ready. Try again.");
            return false;
        }
        bare_wake();
        return true;
    }
    edsyntax_scan_free(Y.scan);
    Y.scan = NULL;
    Y.reading = false;
    picker_collect(Y.raw);
    if (Y.count <= 0) { picker_close(d); app_toast("This document has no symbols."); return false; }
    return true;
}

static void picker(bool top) {
    EdDoc *d = by_uid(Y.doc);
    if (!has_text(d)) { Y.open = false; return; }
    Y.frames++;
    if (top && esc_now) { picker_close(d); return; }   /* also while the parse is not complete */
    if (Y.reading && !picker_read(d)) return;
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
                        .border = 1, .border_color = L.edge, .shadow = L.float_shadow,
                        .opacity = shown ? 1.0f : BARE_ZERO, .scale = shown ? 1.0f : 0.96f,
                        .offset = { 0, shown ? 0.0f : -10.0f }, .animate = L.ui) {
                bare_row(.width = BARE_GROW, .height = 50, .pad = { 0, 12, 0, 14 }, .gap = 12, .align = BARE_CENTER) {
                    ui_icon(IC_LIST, 16, L.accent);
                    BareBox plain = { .color = { 0, 0, 0, 0 }, .border = 0 };
                    BareTextStyle ts = { .font = app.font, .size = 17, .color = L.text };
                    if (Y.frames <= 2) bare_focus(BARE_ID("sym_field"));
                    BareState f = bare_input(Y.text, sizeof Y.text, .id = BARE_ID("sym_field"), .style = &plain,
                                             .text_style = &ts, .width = BARE_GROW, .caret = L.accent,
                                             .placeholder = "Enter part of the name", .label = label);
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
                        bare_text(Y.reading ? "Reading the symbols\xE2\x80\xA6" : "Nothing matches", .font = app.font,
                                  .size = 13, .color = L.faint);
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

/* ---- encoding and line endings (the status line, `coder encoding`, `coder reopen`, `coder eol`) --------------- */

typedef struct EncChoice {
    const char *arg;                /* the word of the command */
    EdEncoding enc;
    bool bom;
} EncChoice;
static const EncChoice ENC[] = {
    { "utf-8", ED_ENC_UTF8, false }, { "utf-8-bom", ED_ENC_UTF8, true }, { "utf-16le", ED_ENC_UTF16LE, true },
    { "utf-16be", ED_ENC_UTF16BE, true }, { "ansi", ED_ENC_ANSI, false },
};
#define ENC_COUNT ((int)(sizeof ENC / sizeof ENC[0]))

typedef struct EolChoice {
    const char *arg;
    const char *label;
    EdEol eol;
} EolChoice;
static const EolChoice EOLS[] = { { "crlf", "CRLF", ED_EOL_CRLF }, { "lf", "LF", ED_EOL_LF }, { "cr", "CR", ED_EOL_CR } };
#define EOL_COUNT ((int)(sizeof EOLS / sizeof EOLS[0]))

/* The name of a code page: the common ones by name, else "code page {n}". */
static void code_page_name(char *out, int cap, uint32_t cp) {
    static const struct { uint32_t cp; const char *name; } names[] = {
        { 874, "Windows-874" }, { 932, "Shift-JIS" }, { 936, "GBK" }, { 949, "Korean" }, { 950, "Big5" },
        { 1250, "Windows-1250" }, { 1251, "Windows-1251" }, { 1252, "Windows-1252" }, { 1253, "Windows-1253" },
        { 1254, "Windows-1254" }, { 1255, "Windows-1255" }, { 1256, "Windows-1256" }, { 1257, "Windows-1257" },
        { 1258, "Windows-1258" },
    };
    for (int i = 0; i < countof(names); i++)
        if (names[i].cp == cp) { snprintf(out, (size_t)cap, "%s", names[i].name); return; }
    snprintf(out, (size_t)cap, "code page %u", (unsigned)cp);
}

/* The encoding as the status line and the sheets say it. */
static void encoding_name(char *out, int cap, const EdFileInfo *i) {
    switch (i->encoding) {
    case ED_ENC_UTF16LE: snprintf(out, (size_t)cap, i->bom ? "UTF-16 LE" : "UTF-16 LE without BOM"); break;
    case ED_ENC_UTF16BE: snprintf(out, (size_t)cap, i->bom ? "UTF-16 BE" : "UTF-16 BE without BOM"); break;
    case ED_ENC_ANSI: {
        char cp[32];
        code_page_name(cp, sizeof cp, i->code_page ? i->code_page : plat_ansi_code_page());
        snprintf(out, (size_t)cap, "ANSI (%s)", cp);
        break;
    }
    default: snprintf(out, (size_t)cap, i->bom ? "UTF-8 with BOM" : "UTF-8"); break;
    }
}

static const char *eol_label(EdEol e) {
    return e == ED_EOL_CRLF ? "CRLF" : e == ED_EOL_LF ? "LF" : e == ED_EOL_CR ? "CR" : "No line ending";
}

static void eol_name(char *out, int cap, const EdFileInfo *i) {
    if (i->eol == ED_EOL_MIXED) snprintf(out, (size_t)cap, "Mixed (%s)", eol_label(i->new_eol));
    else snprintf(out, (size_t)cap, "%s", eol_label(i->eol));
}

static const EncChoice *enc_find(const char *arg) {
    for (int i = 0; arg && i < ENC_COUNT; i++) if (_stricmp(arg, ENC[i].arg) == 0) return &ENC[i];
    return NULL;
}

/* ANSI is the same as UTF-8 when the system code page is UTF-8: then only a document that is ANSI already has it. */
static bool enc_usable(const EdDoc *d, const EncChoice *c) {
    return c->enc != ED_ENC_ANSI || plat_ansi_code_page() != 65001 || d->info.encoding == ED_ENC_ANSI;
}

static const char *const NO_ANSI = "ANSI isn't available because the system code page is UTF-8.";

/* The save uses this encoding from now on. The text does not change. */
static void set_encoding(EdDoc *d, const EncChoice *c) {
    bool same = (d->info.encoding == c->enc || (c->enc == ED_ENC_UTF8 && d->info.encoding == ED_ENC_UNKNOWN)) &&
                (c->enc == ED_ENC_ANSI || d->info.bom == c->bom);
    if (same) return;
    d->info.encoding = c->enc;
    d->info.bom = c->bom;
    d->info.code_page = c->enc != ED_ENC_ANSI ? 0
                      : d->fmt0.enc == ED_ENC_ANSI && d->fmt0.code_page ? d->fmt0.code_page : plat_ansi_code_page();
    format_update(d);
}

static void set_eol(EdDoc *d, EdEol e) {
    if (d->info.eol == e) return;
    d->info.eol = e;
    d->info.new_eol = e;   /* the map of a mixed file is not used for a file with one style */
    format_update(d);
}

static void menu_open(int kind, const EdDoc *d) {
    M.kind = kind;
    M.doc = d->uid;
    M.frames = 0;
    M.hot = -1;
    M.seq++;
    bare_focus(0);
}

bool ui_coder_run(int id, const char *const *argv, int argc) {
    EdDoc *d;
    switch (id) {
    case UC_CODER_SAVE:
        d = current();
        if (!has_text(d)) { app_toast("%s", NO_DOC); return false; }
        return save_doc(d, false, THEN_NONE) != SAVE_FAILED;
    case UC_CODER_SAVE_AS:
        d = current();
        if (!has_text(d)) { app_toast("%s", NO_DOC); return false; }
        if (d->info.read_only & ED_RO_ENCODING) { save_failed(d, save_reason_ro(ED_RO_ENCODING)); return false; }
        if (argc) {
            wchar_t to[ADDR_MAX];
            w_from_u8(to, ADDR_MAX, argv[0], -1);
            return coder_saveas_run(d->uid, to);
        }
        coder_saveas_open(d->uid, THEN_NONE);
        return true;
    case UC_CODER_COMPLETE:
        d = need_text();
        if (!d) return false;
        if (d != visible()) bring(d);
        coder_focus_text();
        coder_complete_want();
        return true;
    case UC_CODER_PROBLEMS: coder_problems_toggle(); ui_coder_show(true); return true;
    case UC_CODER_BACK:
        if (!coder_back()) { app_toast("There is no place to go back to."); return false; }
        return true;
    case UC_CODER_HOVER: case UC_CODER_PROBLEM: case UC_CODER_PROBLEM_BACK: case UC_CODER_REFERENCES: case UC_CODER_DEFINITION:
    case UC_CODER_RENAME: case UC_CODER_FORMAT: case UC_CODER_TRUST:   /* the language server (ui_coder_lsp.c) */
        d = need_text();
        if (!d) return false;
        if (d != visible()) bring(d);
        switch (id) {
        case UC_CODER_HOVER: coder_hover_at_caret(d->uid); return true;
        case UC_CODER_PROBLEM: return coder_problem_go(d->uid, 1);
        case UC_CODER_PROBLEM_BACK: return coder_problem_go(d->uid, -1);
        case UC_CODER_REFERENCES: return coder_lsp_references(d->uid);
        case UC_CODER_DEFINITION: return coder_lsp_definition(d->uid);
        case UC_CODER_RENAME: coder_rename_open(d->uid); return true;
        case UC_CODER_TRUST: coder_trust_open(d->uid); return true;
        default: return coder_lsp_format(d->uid, 0, NULL);
        }
    case UC_CODER_BLAME:
        coder_blame_toggle();
        app_toast(coder_blame_on() ? "The line of the caret shows who changed it last." : "The line of the caret doesn't show who changed it.");
        return true;
    case UC_CODER_PREVIEW:
        d = need_text();
        if (!d) return false;
        if (d != visible() || !W.shown) bring(d);
        ui_coder_show(true);
        return coder_md_toggle(d->uid);
    case UC_CODER_RUN: {
        d = need_text();
        if (!d) return false;
        if (d->load_flags & ED_LOAD_COPY) return coder_run_file(d->uid);
        bring(d);
        ui_coder_show(true);            /* the terminal is there */
        uint32_t uid = d->uid;
        if ((modified(d) || untitled(d)) && save_doc(d, false, THEN_RUN) != SAVE_DONE) return true;     /* it goes on after the save */
        return coder_run_file(uid);
    }
    case UC_CODER_SPLIT: return split_toggle();
    case UC_CODER_STICKY: coder_sticky_toggle(); return true;
    case UC_CODER_BOOKMARKS: ui_coder_show(true); coder_pins_show(); return true;
    case UC_CODER_FOLD: case UC_CODER_UNFOLD: case UC_CODER_FOLD_ALL: case UC_CODER_UNFOLD_ALL:   /* ui_coder_fold.c */
    case UC_CODER_BOOKMARK: case UC_CODER_BOOKMARK_NEXT: case UC_CODER_BOOKMARK_BACK:
        d = need_text();
        if (!d) return false;
        if (d != visible()) bring(d);
        switch (id) {
        case UC_CODER_FOLD: case UC_CODER_UNFOLD: coder_fold_here(d->uid, id == UC_CODER_UNFOLD); return true;
        case UC_CODER_FOLD_ALL: case UC_CODER_UNFOLD_ALL: coder_fold_all(d->uid, id == UC_CODER_UNFOLD_ALL); return true;
        case UC_CODER_BOOKMARK: coder_pin_toggle(d->uid); return true;
        default: return coder_pin_go(d->uid, id == UC_CODER_BOOKMARK_NEXT ? 1 : -1);
        }
    case UC_CODER_COMPLETE_AUTO:
        coder_complete_set(!coder_complete_on());
        app_toast(coder_complete_on() ? "Completions show while you type." : "Completions show only with Ctrl+Space.");
        return true;
    case UC_CODER_FORMAT_SAVE:
        app_toast(coder_format_toggle(0) ? "Each save formats the document with its language server." : "A save doesn't format the document.");
        return true;
    case UC_CODER_TRIM_SAVE:
        app_toast(coder_format_toggle(1) ? "Each save removes the spaces at line ends." : "A save keeps the spaces at line ends.");
        return true;
    case UC_CODER_NEWLINE_SAVE:
        app_toast(coder_format_toggle(2) ? "Each save ends the text with a new line." : "A save keeps the end of the text as it is.");
        return true;
    case UC_CODER_SAVE_ALL:
        if (!ui_coder_unsaved()) { bare_announce("All documents are saved.", false); return true; }
        if (P.doc && P.owned && modified(P.doc) && W.count) preview_to_workspace(false);
        save_all(THEN_ALL);
        return true;
    case UC_CODER_NEW:
        if (!room() || !doc_blank(NULL)) return false;
        W.shown = false;
        ui_coder_show(true);
        return true;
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
        if ((d = big_shown()) != NULL && id == UC_CODER_FIND) {   /* the find field of the large-file view */
            ui_big_focus(d->big, UI_BIG_FIND);
            return true;
        }
        if (!(d = need_text())) return false;
        bring(d);
        bare_editor_open(d->doc, id == UC_CODER_FIND ? BARE_EDITOR_BAR_FIND : BARE_EDITOR_BAR_REPLACE);
        return true;
    case UC_CODER_GOTO: {
        if ((d = big_shown()) != NULL) {   /* the large-file view */
            long long line = argc ? strtoll(argv[0], NULL, 10) : 0;
            if (argc < 1) ui_big_focus(d->big, UI_BIG_GOTO);
            else ui_big_go(d->big, line > 1 ? (uint64_t)line - 1 : 0);
            return true;
        }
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
    case UC_CODER_CHANGES:
        W.changes = !W.changes;
        db_set_bool("coder.changes", W.changes);
        return true;
    case UC_CODER_CHANGE: case UC_CODER_CHANGE_BACK: {
        if (!(d = need_text())) return false;
        if (!W.changes) {
            W.changes = true;
            db_set_bool("coder.changes", true);
        }
        int n = 0;
        const EdMark *m = edmarks_get(d->marks, &n);
        int k = edmarks_next(m, n, bare_doc_caret(d->doc).line, id == UC_CODER_CHANGE ? 1 : -1);
        if (k < 0) {
            app_toast(edmarks_from_commit(d->marks) ? "\"%s\" has no changes since the last commit."
                                                    : "\"%s\" has no changes since you opened it.", d->name);
            return false;
        }
        bring(d);
        int lines = bare_doc_lines(d->doc);
        BareTextPos p = { m[k].line < lines ? m[k].line : lines - 1, 0 };
        bare_doc_select(d->doc, p, p);
        bare_editor_open(d->doc, BARE_EDITOR_BAR_NONE);
        bare_focus(editor_id(d));
        static const char *const what[] = { "Added", "Changed", "Deleted" };
        char said[96];
        snprintf(said, sizeof said, "%s, line %d. Change %d of %d.", what[m[k].kind], p.line + 1, k + 1, n);
        bare_announce(said, false);
        return true;
    }
    case UC_CODER_SYMBOL:
        if (!(d = need_text())) return false;
        return picker_open(d);
    case UC_CODER_HEX:
        d = current();
        if (!d || d->compare) { app_toast("%s", NO_DOC); return false; }
        if (untitled(d)) { app_toast("%s", NO_FILE); return false; }
        if (d->hex_on && W.shown && d == active_doc()) {   /* the hex view is on the screen: back to the text */
            d->hex_on = false;
            W.focus_next = true;
            return true;
        }
        return hex_show(d);
    case UC_CODER_FOLDER:   /* ui_commands.c gives the folder; here: the folder of the tab */
        return ui_coder_find_open(NULL);
    case UC_CODER_ENCODING: case UC_CODER_EOL: {
        if (!(d = need_text())) return false;
        if (d->info.read_only) {
            const char *why = read_only_reason(d->info.read_only);
            app_toast("%s", why ? why : "Read-only.");
            return false;
        }
        const EncChoice *ec = id == UC_CODER_ENCODING && argc ? enc_find(argv[0]) : NULL;
        const EolChoice *oc = NULL;
        for (int i = 0; id == UC_CODER_EOL && argc && i < EOL_COUNT; i++)
            if (_stricmp(argv[0], EOLS[i].arg) == 0) oc = &EOLS[i];
        if (argc && !ec && !oc) { app_toast("\"%s\" isn't a choice here.", argv[0]); return false; }
        to_workspace(d);
        if (!argc) { menu_open(id == UC_CODER_ENCODING ? MENU_C_ENCODING : MENU_C_EOL, d); return true; }
        if (ec && !enc_usable(d, ec)) { app_toast("%s", NO_ANSI); return false; }
        if (ec) set_encoding(d, ec);
        else set_eol(d, oc->eol);
        return true;
    }
    case UC_CODER_REOPEN: {
        d = current();
        if (!d || !d->loaded || d->compare) { app_toast("%s", NO_DOC); return false; }
        if (untitled(d)) { app_toast("%s", NO_FILE); return false; }
        if (modified(d)) { app_toast("Save or close the changes first."); return false; }
        if (!argc) {
            if (!has_text(d)) { app_toast("%s", NO_DOC); return false; }
            to_workspace(d);
            menu_open(MENU_C_ENCODING, d);
            return true;
        }
        const EncChoice *ec = enc_find(argv[0]);
        if (!ec) { app_toast("\"%s\" isn't a choice here.", argv[0]); return false; }
        if (!enc_usable(d, ec)) { app_toast("%s", NO_ANSI); return false; }
        d->enc_as = ec->enc;
        reload(d);
        return true;
    }
    case UC_CODER_RELOAD: case UC_CODER_COMPARE:
        d = current();
        if (!d || !d->loaded || d->compare || (id == UC_CODER_COMPARE && !has_text(d))) {
            app_toast("%s", NO_DOC);
            return false;
        }
        if (untitled(d)) { app_toast("%s", NO_FILE); return false; }
        if (d->disk && id == UC_CODER_COMPARE) {   /* the change bar has the file on disk */
            compare_open(d, d->disk);
        } else if (d->disk) {
            EdLoad *r = d->disk;
            d->disk = NULL;
            apply_reload(d, r);
        } else {
            check_request(d, id == UC_CODER_COMPARE ? CHECK_COMPARE : CHECK_RELOAD);
        }
        return true;
    default:
        return false;
    }
}

/* ---- drawing ----------------------------------------------------------------------------------------------------- */

/* The colours of the changed lines: green for added, blue for changed, red for deleted. High contrast has two system
 * colours, and the shape of a deleted line is different. */
static BareColor mark_color(EdMarkKind k) {
    if (app.high_contrast) return k == ED_MARK_CHANGED ? L.accent : L.text;
    if (k == ED_MARK_ADDED) return L.dark ? BARE_RGB(63, 185, 80) : BARE_RGB(36, 145, 60);
    if (k == ED_MARK_CHANGED) return L.dark ? BARE_RGB(56, 150, 240) : BARE_RGB(0, 105, 200);
    return L.dark ? BARE_RGB(248, 81, 73) : BARE_RGB(205, 45, 45);
}

/* The marks in the form of Bare. The array is valid until the next call. */
static const BareLineMark *line_marks(const EdDoc *d, int *n) {
    static BareLineMark *out;
    static int cap;
    const EdMark *m = edmarks_get(d->marks, n);
    if (!W.changes) *n = 0;
    if (*n > cap) {
        BareLineMark *p = realloc(out, sizeof *p * (size_t)*n * 2);
        if (!p) *n = cap;
        else { out = p; cap = *n * 2; }
    }
    for (int i = 0; i < *n; i++) out[i] = (BareLineMark){ m[i].line, m[i].count, mark_color(m[i].kind) };
    return out;
}

/* The minimap of the preview pane is a small part of the pane. */
static float preview_map(void) {
    float w = PREVIEW_W * 0.16f;
    return w < 40 ? 40 : w > 80 ? 80 : w;
}

/* Each key of the text area: the completion list first (ui_coder_complete.c), then the hover card. */
static bool doc_key(void *user, int key, int mods) {
    (void)user;
    if (coder_complete_key(key, mods)) return true;
    return coder_hover_key(key);
}

static void draw_editor(EdDoc *d, bool preview) {
    int nmarks = 0, nnotes = 0, nfolds = 0, npins = 0;
    const BareFold *folds = preview ? NULL : coder_folds(d->uid, &nfolds);
    const int *pins = preview ? NULL : coder_pins(d->uid, &npins);
    const BareLineNote *notes = preview ? coder_lsp_lines(d->uid, &nnotes) : coder_notes(d->uid, &nnotes);
    const BareLineMark *marks = line_marks(d, &nmarks);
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
    if (!preview && W.focus_next && !S.kind && d == active_doc()) { W.focus_next = false; bare_focus(id); }
    uint64_t ver = edsyntax_version(d->syn);
    bare_editor(d->doc, .id = id, .style = &box, .size = preview ? 12.0f : 13.0f, .line_height = 1.45f,
                .tab_size = d->indent.width, .spaces = !d->indent.tabs, .line_numbers = !preview,
                .wrap = preview || W.wrap, .highlight_line = !preview, .read_only = d->info.read_only != 0,
                .comment = d->comment[0] ? d->comment : NULL, .auto_close = edlang_pairs(d->lang),
                .spans = d->syn || d->compare ? line_spans : NULL, .spans_user = d, .spans_version = ver * 4 + look_key(),
                .finder = &finder, .minimap = W.minimap, .minimap_width = preview ? preview_map() : 0,
                .marks = marks, .mark_count = nmarks, .mark_lane = !d->compare, .overview = true,
                .label = d->label, .caret = L.accent, .key = doc_key, .key_user = d,
                .notes = notes, .note_count = nnotes, .folding = !preview, .folds = folds, .fold_count = nfolds,
                .pins = pins, .pin_count = npins, .pin_color = L.accent,
                .sticky = preview ? NULL : coder_sticky, .sticky_user = &d->uid, .sticky_color = back,
                .selection = alpha_of(L.accent, L.dark ? 110 : 80));
    bare_set_theme(&saved);
    if (preview || d == active_doc()) coder_complete_after(d->uid);
    coder_hover_after(d->uid);
}

static void size_text(char *out, int cap, uint64_t size) { fmt_size(out, cap, size); }

static void open_preview_in_editor(void);

/* What shows in place of the editor: binary, a large file in the preview pane, online-only, a read error. */
static void notice(EdDoc *d, bool preview) {
    char msg[NAME_MAX_U8 + 160], size[32];
    bool hex = false, open = false;
    switch (d->info.kind) {
    case ED_KIND_LARGE_LINE: case ED_KIND_TOO_LARGE:
        if (d->big && ui_big_binary(d->big)) {   /* the first 64 KB are not text */
            snprintf(msg, sizeof msg, "\"%s\" isn't a text file.", d->name);
            hex = true;
            break;
        }
        size_text(size, sizeof size, d->info.disk.size);
        snprintf(msg, sizeof msg, "\"%s\" is %s. It opens read-only in the editor.", d->name, size);
        open = preview;
        hex = !preview;   /* the workspace shows this only when the large-file view could not start */
        break;
    case ED_KIND_HEX:
        snprintf(msg, sizeof msg, "\"%s\" isn't a text file.", d->name);
        hex = true;
        break;
    case ED_KIND_ONLINE_ONLY:
        snprintf(msg, sizeof msg, "\"%s\" is online-only. Download it to open it here.", d->name);
        break;
    default:
        snprintf(msg, sizeof msg, "Couldn't read \"%s\" because %s.", d->name, err_reason(d->err, false));
        break;
    }
    bare_column(.width = BARE_GROW, .height = BARE_GROW, .padding = 18, .gap = 12, .align = BARE_CENTER,
                .justify = BARE_CENTER) {
        ui_icon(IC_INFO, 26, L.faint);
        bare_text(msg, .font = app.font, .size = L.font, .color = L.text, .align = BARE_CENTER,
                  .shadow = L.text_shadow);
        if (hex && ui_button(BARE_IDI("coder_hex", d->uid), 0, "Show in hex view", true, false).clicked)
            ui_cmd(UC_CODER_HEX, active_tab());
        if (open && ui_button(BARE_IDI("coder_big_open", d->uid), 0, "Open in editor", true, false).clicked)
            open_preview_in_editor();
    }
}

static void opening(EdDoc *d) {
    char msg[NAME_MAX_U8 + 32];
    snprintf(msg, sizeof msg, "Opening \"%s\"", d->name);
    bare_column(.width = BARE_GROW, .height = BARE_GROW, .align = BARE_CENTER, .justify = BARE_CENTER) {
        bare_text(msg, .font = app.font, .size = L.font, .color = L.faint, .shadow = L.text_shadow);
    }
}

/* The empty editor of the preview pane: the surface of the editor (the colour, the radius and the border of
 * draw_editor). "Opening" shows on it only after PREVIEW_OPENING, so a fast load shows no text. */
static void empty_editor(const char *name) {
    double wait = PREVIEW_OPENING - (bare_time() - P.since);
    if (wait > 0) bare_wake_in((float)wait);
    bare_column(.width = BARE_GROW, .height = BARE_GROW, .radius = L.liquid ? 12.0f : 4.0f, .color = surface(),
                .border = 1, .border_color = L.field_border, .align = BARE_CENTER, .justify = BARE_CENTER) {
        if (wait <= 0) {
            char msg[NAME_MAX_U8 + 32];
            snprintf(msg, sizeof msg, "Opening \"%s\"", name);
            bare_text(msg, .font = app.font, .size = L.font, .color = L.faint, .shadow = L.text_shadow);
        }
    }
}

/* Starts the large-file view of a large file (the workspace, and the preview pane). */
static void big_start(EdDoc *d) {
    if (!is_big(d) || d->big || d->big_failed) return;
    /* the first view measures from the open; a view after Reload measures from now */
    d->big = ui_big_open(d->path, d->uid, d->opened_at > 0 ? d->opened_at : bare_time());
    d->opened_at = 0;
    if (!d->big) d->big_failed = true;
}

static void body(EdDoc *d, bool preview) {
    if (!preview) big_start(d);   /* the preview starts it in ui_coder_preview_wants */
    if (!preview && d->big && !d->hex_tried && ui_big_binary(d->big)) {
        d->hex_tried = true;   /* a binary file: the hex view */
        d->hex_on = true;
    }
    if (!preview && d->loaded && d->hex_on && !d->hex) {
        d->hex = ui_hex_open(d->path, d->uid);
        if (!d->hex) {
            d->hex_on = false;
            app_toast("Couldn't read \"%s\" because %s.", d->name, err_reason(plat_last_error(), false));
        }
    }
    if (!d->loaded) {
        if (preview) empty_editor(d->name);
        else opening(d);
    } else if (!preview && d->hex_on && d->hex) {
        if (ui_hex_draw(d->hex)) {   /* Escape: back to the text, or to the notice */
            d->hex_on = false;
            W.focus_next = true;
        }
    } else if (preview && d->big && !ui_big_binary(d->big)) {
        ui_big_draw_preview(d->big);   /* the lines only: the file list keeps the keys */
    } else if (!preview && d->big && !ui_big_binary(d->big)) {
        if (W.focus_next && !S.kind && d == active_doc()) {
            W.focus_next = false;
            ui_big_focus(d->big, UI_BIG_LIST);
        }
        if (ui_big_draw(d->big)) hex_show(d);   /* "Show in hex view" */
    } else if (d->info.kind != ED_KIND_TEXT || !d->doc) {
        notice(d, preview);
    } else {
        draw_editor(d, preview);
    }
}

static void changes_dot(void) {
    bare_box(.width = 8, .height = 8, .radius = 4, .color = L.accent);
}

/* ---- the preview ------------------------------------------------------------------------------------------------- */

/* The name classes (section 2.1). The name is only the first guess: the sniff of the content decides. NAME_TEXT:
 * probably text (the editor frame shows during the sniff). NAME_BINARY: always binary (the classic preview, no
 * sniff). NAME_UNKNOWN: all other names (the blank pane during the sniff). */
static bool in_list(const char *s, const char *const *list, int n) {
    for (int i = 0; i < n; i++) if (_stricmp(s, list[i]) == 0) return true;
    return false;
}

static int name_class(const FsEntry *e) {
    static const char *const text[] = {
        "txt", "md", "log", "ini", "cfg", "json", "xml", "csv", "c", "h", "cpp", "hpp", "cs", "py", "js", "ts", "tsx",
        "jsx", "css", "html", "htm", "rs", "go", "java", "kt", "lua", "sh", "ps1", "bat", "cmd", "yml", "yaml", "toml",
        "sql", "gitignore", "cmake", "cc", "cxx", "hh", "hxx", "markdown", "pyw", "mjs", "cjs", "bash",
        "vue", "svelte", "php", "rb", "swift", "gradle", "props", "targets", "vcxproj", "sln", "srt", "vtt", "tex",
        "diff", "patch", "rst", "adoc", "conf", "properties", "env" };
    /* obj, dat and bin are not here: they are often text, so the sniff decides them */
    static const char *const binary[] = {
        "exe", "dll", "sys", "msi", "zip", "7z", "rar", "gz", "tgz", "xz", "bz2", "tar", "cab", "iso", "img", "vhd",
        "vhdx", "pdf", "doc", "docx", "xls", "xlsx", "ppt", "pptx", "odt", "jpg", "jpeg", "png", "gif", "webp", "bmp",
        "heic", "avif", "ico", "tif", "tiff", "psd", "mp3", "wav", "flac", "ogg", "m4a", "aac", "wma", "mp4", "mkv",
        "mov", "webm", "avi", "wmv", "m4v", "ttf", "otf", "woff", "woff2", "lib", "pdb", "o", "a", "so", "class",
        "jar", "pyc", "db", "sqlite", "lnk" };
    static const char *const names[] = {
        "LICENSE", "COPYING", "README", "CHANGELOG", "AUTHORS", "NOTICE", "CODEOWNERS", "Makefile", "GNUmakefile",
        "Dockerfile", "Containerfile", "Vagrantfile", "Gemfile", "Rakefile", "Procfile", ".editorconfig", ".env",
        ".npmrc", ".clang-format" };
    const char *x = e->name + e->ext;
    if (x[0]) {
        if (in_list(x, text, countof(text)) || edlang_for(e->name, NULL)) return NAME_TEXT;
        if (in_list(x, binary, countof(binary))) return NAME_BINARY;
    }
    if (in_list(e->name, names, countof(names)) || _strnicmp(e->name, ".git", 4) == 0) return NAME_TEXT;
    return NAME_UNKNOWN;
}

/* The sniff cache: the verdicts of the last files. The key is the path, the size and the written time, so a
 * changed file has a new key. Only the verdicts of ED_KIND_TEXT and ED_KIND_HEX go into it. */
#define SNIFF_CACHE 128
static struct { uint64_t key; uint8_t verdict; } SC[SNIFF_CACHE];
static int sc_next;

static uint64_t sniff_key(const wchar_t *path, uint64_t size, uint64_t mtime) {
    uint64_t h = ed_hash(ED_HASH_START, path, wcslen(path) * sizeof *path);
    h = ed_hash(h, &size, sizeof size);
    h = ed_hash(h, &mtime, sizeof mtime);
    return h ? h : 1;
}

static int cache_get(uint64_t key) {
    for (int i = 0; i < SNIFF_CACHE; i++) if (key && SC[i].key == key) return SC[i].verdict;
    return V_PENDING;
}

static void cache_put(uint64_t key, int verdict) {
    if (!key) return;
    for (int i = 0; i < SNIFF_CACHE; i++) if (SC[i].key == key) { SC[i].verdict = (uint8_t)verdict; return; }
    SC[sc_next].key = key;
    SC[sc_next].verdict = (uint8_t)verdict;
    sc_next = (sc_next + 1) % SNIFF_CACHE;
}

/* The verdict of a sniff result. Online-only and read errors: the name decides (the editor shows its notice). */
static int verdict_of(const EdLoad *r, int cls, uint64_t key) {
    if (r->info.kind == ED_KIND_TEXT) { cache_put(key, V_TEXT); return V_TEXT; }
    if (r->info.kind == ED_KIND_HEX) { cache_put(key, V_BINARY); return V_BINARY; }
    return cls == NAME_TEXT ? V_TEXT : V_BINARY;
}

/* A sniff of the first ED_SNIFF_BYTES of the file on the loader thread (0: no loader or no memory). */
static uint64_t sniff_start(const wchar_t *path, uint32_t flags) {
    if (!W.loader) return 0;
    wchar_t api[ADDR_MAX];
    path_for_api(api, ADDR_MAX, path);
    return edload_request(W.loader, api, ED_LOAD_SNIFF | flags);
}

/* The prefetch (section 2.7): the results of the sniffs of the neighbours go into the cache. */
static void prefetch_take(void) {
    for (int i = 0; i < PREFETCH_MAX && W.loader; i++) {
        if (!P.pre[i].ticket) continue;
        EdLoad *r = edload_take(W.loader, P.pre[i].ticket);
        if (!r) continue;
        if (r->info.kind == ED_KIND_TEXT) cache_put(P.pre[i].key, V_TEXT);
        else if (r->info.kind == ED_KIND_HEX) cache_put(P.pre[i].key, V_BINARY);
        edload_free(r);
        P.pre[i].ticket = 0;
    }
}

/* The key of the entry at pos for a prefetch (0: no entry, a folder or a binary name), and its path. */
static uint64_t neighbour(Tab *t, int pos, wchar_t *path) {
    if (pos < 0 || pos >= tab_count(t)) return 0;
    const FsEntry *n = tab_at(t, pos);
    if (!n || fs_is_dir(n) || name_class(n) == NAME_BINARY) return 0;
    tab_entry_path(t, n, path, ADDR_MAX);
    return sniff_key(path, n->size, n->mtime);
}

/* Cancels each prefetch that is not for a neighbour of the focus entry. start: sniff the neighbours that the cache
 * does not have (at the tail of the queue, no prefetch in an archive). */
static void prefetch(Tab *t, const FsEntry *e, bool start) {
    static wchar_t paths[2][ADDR_MAX];
    uint64_t keys[2] = { 0, 0 };
    if (P.on && t && e && !t->arc) {
        int p = tab_find(t, e->id);
        if (p >= 0) {
            keys[0] = neighbour(t, p - 1, paths[0]);
            keys[1] = neighbour(t, p + 1, paths[1]);
        }
    }
    for (int i = 0; i < PREFETCH_MAX; i++) {
        if (!P.pre[i].ticket || P.pre[i].key == keys[0] || P.pre[i].key == keys[1]) continue;
        if (W.loader) edload_cancel(W.loader, P.pre[i].ticket);
        P.pre[i].ticket = 0;
    }
    if (!start) return;
    for (int k = 0; k < 2; k++) {
        if (!keys[k] || cache_get(keys[k]) != V_PENDING) continue;
        int slot = -1;
        bool have = false;
        for (int i = 0; i < PREFETCH_MAX; i++) {
            if (P.pre[i].ticket && P.pre[i].key == keys[k]) have = true;
            else if (!P.pre[i].ticket && slot < 0) slot = i;
        }
        if (have || slot < 0) continue;
        P.pre[slot].ticket = sniff_start(paths[k], 0);
        P.pre[slot].key = keys[k];
    }
}

/* The preview goes back to the classic preview until the focus moves: the full load found a binary file. The
 * document has no BareDoc, so it has no changes, and preview_leave frees it. */
static void preview_drop(void) {
    cache_put(P.key, V_BINARY);
    preview_leave();
    P.dropped = true;
}

/* CONQUEROR_PREVIEW_LOG=file: one line each time the pane state changes: "ms name class state". The class is
 * text, unknown or binary (the class of the name, section 2.1), or none (a folder or no entry). The state is classic,
 * blank, frame (the empty editor), opening (the load is in work), editor, big (the large-file view) or notice (the
 * editor shows a notice). The log changes no behaviour. It writes nothing when the variable is not set. */
static void preview_log(const char *name, const char *cls, const char *state) {
    static FILE *f;
    static bool tried;
    static double t0;
    static char last[NAME_MAX_U8 + 32];
    if (!tried) {
        tried = true;
        const char *path = getenv("CONQUEROR_PREVIEW_LOG");
        if (path && path[0]) f = fopen(path, "w");
        t0 = bare_time();
    }
    if (!f) return;
    char key[NAME_MAX_U8 + 32];
    snprintf(key, sizeof key, "%s|%s|%s", name, cls, state);
    if (strcmp(key, last) == 0) return;
    snprintf(last, sizeof last, "%s", key);
    fprintf(f, "%.0f\t%s\t%s\t%s\n", (bare_time() - t0) * 1000.0, name, cls, state);
    fflush(f);
}

static void preview_log_state(const FsEntry *e, bool wants) {
    static int logging = -1;
    if (logging < 0) logging = getenv("CONQUEROR_PREVIEW_LOG") != NULL;
    if (!logging) return;
    static const char *const cls_names[] = { "unknown", "text", "binary" };
    const char *cls = e && !fs_is_dir(e) ? cls_names[name_class(e)] : "none";
    const char *st = "classic";
    EdDoc *d = P.doc;
    if (wants) {
        if (P.mode == PM_BLANK) st = "blank";
        else if (!d) st = "frame";
        else if (!d->loaded) st = "opening";
        else if (d->info.kind == ED_KIND_TEXT && d->doc) st = "editor";
        else st = d->info.kind == ED_KIND_TOO_LARGE || d->info.kind == ED_KIND_LARGE_LINE ? "big" : "notice";
    }
    preview_log(e ? e->name : "-", cls, st);
}

static bool preview_wants_inner(Tab *t, const FsEntry *e, const wchar_t *explicit_path, bool show,
                                const wchar_t *copy, bool copy_busy) {
    double now = bare_time();
    wchar_t path[ADDR_MAX];
    path[0] = 0;
    int cls = NAME_BINARY;
    bool tree_mode = explicit_path && explicit_path[0];
    if (show && t && e && !fs_is_dir(e)) {
        cls = name_class(e);
        if (cls != NAME_BINARY) {
            if (copy) { wcsncpy(path, copy, ADDR_MAX - 1); path[ADDR_MAX - 1] = 0; }
            else if (tree_mode) { wcsncpy(path, explicit_path, ADDR_MAX - 1); path[ADDR_MAX - 1] = 0; }
            else if (!t->arc) tab_entry_path(t, e, path, ADDR_MAX);
            else if (!copy_busy) cls = NAME_BINARY;   /* no copy: a large entry, or the copy failed */
        }
        /* a drawing or a model that is text (SVG, OBJ): its picture, and its text only when it has no picture */
        if (cls != NAME_BINARY && !t->arc && !t->remote && ui_pic_class_shows(e->name + e->ext) && pics_class(e->name + e->ext) != PIC_NONE &&
            !ui_pic_gone(path, e->size, e->mtime)) cls = NAME_BINARY;
    }
    bool on = cls != NAME_BINARY;
    uint64_t eid = on ? e->id : 0;
    bool path_diff = tree_mode && on && wcscmp(path, P.path) != 0;
    bool moved = on != P.on || eid != P.eid || (on && t != P.tab) || path_diff;
    if (moved) {   /* the focus changed: the delays start now */
        P.on = on;
        P.eid = eid;
        P.tab = on ? t : NULL;
        P.since = now;
        P.cls = cls;
        P.prefetched = false;
        if (on) {
            snprintf(P.name, sizeof P.name, "%s", e->name);
            P.size = e->size;
            P.mtime = e->mtime;
        }
    }
    if (moved || wcscmp(path, P.path) != 0) {   /* a new file, or the copy of the archive entry is there */
        if (on) {   /* a rename in place keeps the file ID: set the name, size and time again from the entry */
            snprintf(P.name, sizeof P.name, "%s", e->name);
            P.size = e->size;
            P.mtime = e->mtime;
            P.cls = cls;
        }
        preview_leave();
        wcscpy(P.path, path);
        P.dropped = false;
        P.flags = copy ? ED_LOAD_COPY : 0;
        P.verdict = V_PENDING;
        P.key = 0;
        if (path[0]) {
            P.key = sniff_key(path, P.size, P.mtime);
            P.verdict = cache_get(P.key);
            for (int i = 0; i < PREFETCH_MAX; i++) {   /* a prefetch of this file becomes its sniff */
                if (!P.pre[i].ticket || P.pre[i].key != P.key) continue;
                if (P.verdict == V_PENDING && !P.sniff) { P.sniff = P.pre[i].ticket; P.sniff_since = now; }
                else if (W.loader) edload_cancel(W.loader, P.pre[i].ticket);
                P.pre[i].ticket = 0;
            }
            if (P.verdict == V_PENDING && !P.sniff) {
                P.sniff = sniff_start(path, ED_LOAD_FIRST | P.flags);
                P.sniff_since = now;
                if (!P.sniff) P.verdict = P.cls == NAME_TEXT ? V_TEXT : V_BINARY;   /* no loader: the name decides */
            }
        }
    }
    if (moved && !tree_mode) prefetch(t, e, false);
    if (P.sniff && W.loader) {
        EdLoad *r = edload_take(W.loader, P.sniff);
        if (r) {
            P.sniff = 0;
            P.verdict = verdict_of(r, P.cls, P.key);
            edload_free(r);
        }
    }
    if (!tree_mode) prefetch_take();
    if (!tree_mode && P.on && P.verdict != V_PENDING && !P.prefetched) {
        P.prefetched = true;
        prefetch(t, e, true);
    }
    P.drawn = false;
    P.mode = PM_EDITOR;
    if (!P.on || P.dropped || P.verdict == V_BINARY) return false;
    if (P.verdict == V_PENDING) {
        if (P.cls == NAME_TEXT) return true;   /* the empty editor frame */
        double wait = PREVIEW_BLANK - (now - P.since);
        if (wait <= 0) return false;           /* a slow disk: the classic preview */
        bare_wake_in((float)wait);
        P.mode = PM_BLANK;
        return true;
    }
    if (!P.doc) {   /* V_TEXT: the load starts PREVIEW_DELAY after the focus change */
        double wait = PREVIEW_DELAY - (now - P.since);
        if (wait > 0) {
            bare_wake_in((float)wait);
        } else {
            int i = find_path(P.path);
            if (i >= 0) { P.doc = W.docs[i]; P.owned = false; }
            else { P.doc = doc_new(P.path, P.name, P.flags); P.owned = P.doc != NULL; }
        }
    }
    EdDoc *d = P.doc;
    if (d && d->loaded) {
        if (d->info.kind == ED_KIND_HEX) { preview_drop(); return false; }   /* a zero byte after the first 16 KB */
        big_start(d);
        if (d->big && ui_big_binary(d->big)) { preview_drop(); return false; }
    }
    return true;
}

bool ui_coder_preview_wants(Tab *t, const FsEntry *e, bool show, const wchar_t *copy, bool copy_busy) {
    bool r = preview_wants_inner(t, e, NULL, show, copy, copy_busy);
    preview_log_state(e, r);
    return r;
}

bool ui_coder_preview_wants_path(Tab *t, const FsEntry *e, const wchar_t *explicit_path, bool show,
                                 const wchar_t *copy, bool copy_busy) {
    bool r = preview_wants_inner(t, e, explicit_path, show, copy, copy_busy);
    preview_log_state(e, r);
    return r;
}

static void open_preview_in_editor(void) {
    if (P.doc && P.owned) preview_to_workspace(false);
    else if (P.doc) { int i = doc_index(P.doc); if (i >= 0) W.active = i; }
    else if (P.path[0]) { ui_coder_open(P.path); return; }
    ui_coder_show(true);
}

void ui_coder_preview_draw(void) {
    if (P.mode == PM_BLANK) {   /* the pane surface only: no icon, no name, no text */
        P.drawn = false;
        bare_box(.width = PREVIEW_W, .height = BARE_GROW);
        return;
    }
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
        char size[32], when[64], line[260];
        size_text(size, sizeof size, P.size);
        fmt_time(when, sizeof when, P.mtime);
        int k = snprintf(line, sizeof line, "%s  \xC2\xB7  %s", size, when), changes = marks_count(d);
        if (changes && k > 0 && k < (int)sizeof line)
            snprintf(line + k, sizeof line - (size_t)k, changes == 1 ? "  \xC2\xB7  1 change" : "  \xC2\xB7  %d changes", changes);
        char counts[96];
        facts_line(facts_get(P.path, P.size, P.mtime, 0), counts, sizeof counts);
        k = (int)strlen(line);
        if (counts[0]) snprintf(line + k, sizeof line - (size_t)k, "  \xC2\xB7  %s", counts);
        bare_text(line, .font = app.font, .size = 11.5f, .color = L.muted, .nowrap = true, .ellipsis = true,
                  .shadow = L.text_shadow);
        const char *ro = d && d->loaded ? read_only_reason(d->info.read_only) : NULL;
        if (d && d->big && !ui_big_binary(d->big))
            bare_text("Large file: read-only.", .font = app.font, .size = 11.5f, .color = L.text, .shadow = L.text_shadow);
        else if (ro && d->info.kind == ED_KIND_TEXT)
            bare_text(ro, .font = app.font, .size = 11.5f, .color = L.text, .shadow = L.text_shadow);
        if (d && d->bar) bar_view(d, true);
        if (d) body(d, true);
        else empty_editor(P.name);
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
            bool on = i == W.active, dot = modified(d), next = W.other == d->uid;
            char spoken[NAME_MAX_U8 + 24];
            snprintf(spoken, sizeof spoken, dot ? "%s, has changes" : "%s", d->name);
            bare_row(.id = BARE_IDI("coder_tab", d->uid), .width = w, .height = 30, .pad = { 0, 4, 0, 12 }, .gap = 6,
                     .align = BARE_CENTER, .radius = L.liquid ? 15.0f : 4.0f, .focusable = true,
                     .a11y = { .role = BARE_ROLE_TAB, .label = spoken, .selected = on, .index = i + 1, .count = W.count },
                     .color = on ? (L.liquid ? L.accent_soft : L.bar) : BARE_CLEAR, .hover = { .color = L.hover },
                     .border = 1, .border_color = next || (on && !L.liquid) ? L.hairline : BARE_CLEAR,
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
    else if (pick >= 0) { W.active = pick; W.focus_next = true; }
}

static void tool_sep(void) { bare_box(.width = 1, .height = 22, .color = L.hairline); }

static void tools(EdDoc *d) {
    Tab *t = active_tab();
    bool text = has_text(d);
    bool can_save = text && (modified(d) || untitled(d)) && !d->info.read_only;
    bare_row(.id = BARE_ID("coder_tools"), .width = BARE_GROW, .height = 42, .pad = { 0, 8, 0, 8 }, .gap = 4,
             .align = BARE_CENTER, .a11y = { .role = BARE_ROLE_TOOLBAR, .label = "Editor tools" }) {
        if (ui_icon_button(BARE_ID("ct_new"), IC_ADD, true, "New document (Ctrl+N)").clicked) ui_cmd(UC_CODER_NEW, t);
        if (ui_button(BARE_ID("ct_save"), IC_SAVE, "Save", can_save, false).clicked) ui_cmd(UC_CODER_SAVE, t);
        tool_sep();
        if (ui_button(BARE_ID("ct_find"), IC_SEARCH, "Find", text, false).clicked) ui_cmd(UC_CODER_FIND, t);
        if (ui_button(BARE_ID("ct_folder"), IC_FOLDER, "Find in folder", true, false).clicked) ui_cmd(UC_CODER_FOLDER, t);
        if (ui_button(BARE_ID("ct_symbol"), IC_LIST, "Go to symbol", text, false).clicked) ui_cmd(UC_CODER_SYMBOL, t);
        tool_sep();
        if (ui_button(BARE_ID("ct_wrap"), W.wrap ? IC_CHECK : 0, "Word wrap", true, false).clicked) ui_cmd(UC_CODER_WRAP, t);
        if (ui_button(BARE_ID("ct_minimap"), W.minimap ? IC_CHECK : 0, "Minimap", true, false).clicked)
            ui_cmd(UC_CODER_MINIMAP, t);
        if (ui_button(BARE_ID("ct_changes"), W.changes ? IC_CHECK : 0, "Changed lines", true, false).clicked)
            ui_cmd(UC_CODER_CHANGES, t);
        if (ui_button(BARE_ID("ct_hex"), d && d->hex_on ? IC_CHECK : IC_DOC, "Hex view",
                      d != NULL && !d->compare && !untitled(d) && d->info.kind != ED_KIND_ONLINE_ONLY, false).clicked)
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

/* A button of the status line. It opens a menu. The rectangle is where the menu opens. */
static BareRect status_button(BareId id, const char *text, const char *label, bool open, bool *clicked) {
    BareRect r = { 0 };
    bare_row(.id = id, .height = 22, .pad = { 0, 8, 0, 8 }, .align = BARE_CENTER, .radius = L.liquid ? 11.0f : 4.0f,
             .focusable = true, .a11y = { .role = BARE_ROLE_BUTTON, .label = label },
             .color = open ? L.hover : BARE_CLEAR, .hover = { .color = L.hover }, .focus = { .border_color = L.accent },
             .border = 1, .border_color = BARE_CLEAR, .animate = L.fast) {
        BareState st = bare_this();
        r = st.rect;
        if (st.clicked || (st.focused && bare_key_pressed(BARE_KEY_ENTER))) *clicked = true;
        bare_text(text, .font = app.font, .size = 12, .color = L.muted, .nowrap = true, .shadow = L.text_shadow);
    }
    return r;
}

/* The status line of the large-file view: the lines (or the progress of the index), the encoding, the line endings
 * when they are known, and why the view is read-only. */
static void big_status(EdDoc *d, char *out, int cap) {
    EdBigInfo in;
    ui_big_info(d->big, &in);
    if (!in.ready) {
        snprintf(out, (size_t)cap, "%s", in.failed ? "Couldn't read the file." : "");
        return;
    }
    char first[64], enc[64], eol[40] = "", num[32], digits[32];
    if (in.done) {
        int k = snprintf(digits, sizeof digits, "%llu", (unsigned long long)in.lines), o = 0;
        for (int i = 0; i < k && o < (int)sizeof num - 2; i++) {   /* a comma after each three digits */
            if (i && (k - i) % 3 == 0) num[o++] = ',';
            num[o++] = digits[i];
        }
        num[o] = 0;
        snprintf(first, sizeof first, in.lines == 1 ? "%s line" : "%s lines", num);
    } else {
        int pc = in.size ? (int)(in.scanned * 100 / in.size) : 0;
        snprintf(first, sizeof first, "Reading lines: %d %%", pc);
    }
    EdFileInfo f;
    memset(&f, 0, sizeof f);
    f.encoding = in.encoding;
    f.bom = in.bom;
    f.code_page = in.code_page;
    f.eol = in.eol;
    f.new_eol = in.new_eol;
    encoding_name(enc, sizeof enc, &f);
    if (in.eol != ED_EOL_NONE) eol_name(eol, sizeof eol, &f);
    const char *ro = d->info.kind == ED_KIND_TOO_LARGE ? "Read-only: the file is larger than 16 MB."
                                                       : "Read-only: the file has a line longer than 32 KB.";
    snprintf(out, (size_t)cap, "%s  \xC2\xB7  %s%s%s  \xC2\xB7  %s", first, enc, eol[0] ? "  \xC2\xB7  " : "", eol, ro);
}

/* The language server of the document in the status line: the offer to use it, its state, or its problems. */
static void server_button(const EdDoc *d) {
    CoderServer s;
    char text[120], label[160];
    bool click = false;
    coder_lsp_state(d->uid, &s);
    if (s.state <= CODER_SERVER_MISSING) return;
    if (s.state == CODER_SERVER_ASK) snprintf(text, sizeof text, "Use %s", s.name);
    else if (s.state == CODER_SERVER_FAILED) snprintf(text, sizeof text, "%s stopped", s.name);
    else if (s.state == CODER_SERVER_STARTING) snprintf(text, sizeof text, "%s is starting", s.name);
    else if (!s.errors && !s.warnings) snprintf(text, sizeof text, "No problems");
    else {
        int k = 0;
        if (s.errors) k = snprintf(text, sizeof text, s.errors == 1 ? "%d error" : "%d errors", s.errors);
        if (s.warnings) snprintf(text + k, sizeof text - (size_t)k, s.warnings == 1 ? "%s%d warning" : "%s%d warnings", k ? ", " : "", s.warnings);
    }
    snprintf(label, sizeof label, "%s: %s", s.name, text);
    status_button(BARE_ID("coder_server"), text, label, false, &click);
    if (click) ui_cmd(s.state == CODER_SERVER_READY ? UC_CODER_PROBLEMS : UC_CODER_TRUST, active_tab());
}

static void status(EdDoc *d) {
    char text[NAME_MAX_U8 + 256] = "", after[NAME_MAX_U8 + 256] = "", enc[64] = "", eol[40] = "";
    bool buttons = false;
    if (d && d->hex_on && d->hex) {
        char size[32];
        size_text(size, sizeof size, ui_hex_size(d->hex));
        snprintf(text, sizeof text, "Hex view  \xC2\xB7  %s  \xC2\xB7  Read-only", size);
    } else if (d && d->big && !ui_big_binary(d->big)) {
        big_status(d, text, sizeof text);
    } else if (d && has_text(d)) {
        BareTextPos p = bare_doc_caret(d->doc);
        buttons = !d->compare;   /* a comparison has no encoding and no line endings of a file */
        encoding_name(enc, sizeof enc, &d->info);
        eol_name(eol, sizeof eol, &d->info);
        snprintf(text, sizeof text, "Line %d, column %d  \xC2\xB7  %s", p.line + 1, column_of(d->doc, p),
                 d->lang ? edlang_name(d->lang) : "Plain text");
        int k = snprintf(after, sizeof after, "%s: %d", d->indent.tabs ? "Tabs" : "Spaces", d->indent.width);
        const char *ro = read_only_reason(d->info.read_only);
        if (ro && k > 0 && k < (int)sizeof after) snprintf(after + k, sizeof after - (size_t)k, "  \xC2\xB7  %s", ro);
    }
    bool enc_click = false, eol_click = false, next_click = false;
    int changes = buttons ? marks_count(d) : 0;
    bare_row(.id = BARE_ID("coder_status"), .width = BARE_GROW, .height = 28, .pad = { 0, 14, 0, 14 }, .gap = 4,
             .align = BARE_CENTER, .a11y = { .role = BARE_ROLE_STATUS_BAR, .label = "Editor status" }) {
        bare_text(text, .font = app.font, .size = 12, .color = L.muted, .nowrap = true, .ellipsis = !buttons,
                  .shadow = L.text_shadow);
        const char *blame = buttons ? coder_blame_text(d->uid) : "";
        if (blame[0])                   /* the text area draws it; this is for screen readers */
            bare_box(.id = BARE_ID("coder_blame"), .width = 1, .height = 12, .a11y = { .role = BARE_ROLE_TEXT, .label = blame });
        if (buttons) {
            char label[96];
            snprintf(label, sizeof label, "Encoding: %s", enc);
            M.enc_at = status_button(BARE_ID("coder_enc"), enc, label, M.kind == MENU_C_ENCODING, &enc_click);
            snprintf(label, sizeof label, "Line endings: %s", eol);
            M.eol_at = status_button(BARE_ID("coder_eol"), eol, label, M.kind == MENU_C_EOL, &eol_click);
            if (changes) {   /* a click goes to the next one */
                char said[64];
                snprintf(said, sizeof said, "%d %s %s", changes, changes == 1 ? "change" : "changes",
                         edmarks_from_commit(d->marks) ? "since the last commit" : "since you opened it");
                snprintf(label, sizeof label, "Next change: %s", said);
                status_button(BARE_ID("coder_changes"), said, label, false, &next_click);
            }
            server_button(d);
            bare_row(.width = BARE_GROW, .clip = true, .pad = { 0, 0, 0, 6 }) {
                bare_text(after, .font = app.font, .size = 12, .color = L.muted, .nowrap = true, .ellipsis = true,
                          .shadow = L.text_shadow);
            }
        }
    }
    if (enc_click) ui_cmd(UC_CODER_ENCODING, active_tab());
    if (eol_click) ui_cmd(UC_CODER_EOL, active_tab());
    if (next_click) ui_cmd(UC_CODER_CHANGE, active_tab());
}

static void empty_workspace(void) {
    bare_column(.width = BARE_GROW, .height = BARE_GROW, .align = BARE_CENTER, .justify = BARE_CENTER, .gap = 12,
                .padding = 24) {
        ui_icon(IC_DOC, 30, L.faint);
        bare_text("Select a text file and choose \"Open in editor\", or press Ctrl+N for "
                  "a new document.", .font = app.font,
                  .size = L.font, .color = L.muted, .align = BARE_CENTER, .shadow = L.text_shadow);
    }
}

/* ---- two documents side by side ---- */

/* The document next to the active one, or NULL. When that document becomes the active one (a click in its text or its
 * tab, a jump), the two change their parts and both stay in their places. */
static EdDoc *split_other(void) {
    EdDoc *d = active_doc();
    if (W.other && d && d->uid == W.other) {
        W.other = by_uid(W.was) && W.was != d->uid ? W.was : 0;
        W.other_left = !W.other_left;
    }
    EdDoc *o = by_uid(W.other);
    if (!d || !o || doc_index(o) < 0) { W.other = 0; o = NULL; }
    W.was = d ? d->uid : 0;
    return o;
}

static bool split_toggle(void) {
    if (split_other()) { W.other = 0; return true; }
    if (W.count < 2) { app_toast("Open a second document first."); return false; }
    W.other = W.docs[(W.active + 1) % W.count]->uid;
    W.other_left = false;
    W.focus_next = true;
    ui_coder_show(true);
    return true;
}

/* The part without the focus. It shows only a text: a hex view or a large file opens with its button. */
static void split_part(EdDoc *o) {
    bool text = has_text(o) && !o->hex_on;
    char label[NAME_MAX_U8 + 24];
    snprintf(label, sizeof label, "Next to it: %s", o->name);
    bare_column(.id = BARE_ID("coder_part"), .width = BARE_GROW, .height = BARE_GROW, .a11y = { .role = BARE_ROLE_PANE, .label = label }) {
        if (text) body(o, false);
        else {
            bare_column(.width = BARE_GROW, .height = BARE_GROW, .align = BARE_CENTER, .justify = BARE_CENTER, .gap = 10) {
                bare_text(o->name, .font = app.font, .size = L.font, .color = L.text, .shadow = L.text_shadow);
                if (ui_button(BARE_ID("coder_part_show"), 0, "Open here", true, false).clicked) { W.active = doc_index(o); W.focus_next = true; }
            }
        }
    }
    if (text && !S.kind && bare_editor_focused(o->doc) && o != active_doc()) W.active = doc_index(o);
}

static void workspace_body(void) {
    doc_tabs();
    EdDoc *d = active_doc();   /* after the tabs: a click there changes it, and the focus goes to the new one */
    bare_box(.width = BARE_GROW, .height = 1, .color = L.hairline);
    tools(d);
    if (d && d->bar) {
        bare_row(.width = BARE_GROW, .pad = { 0, 8, 6, 8 }) { bar_view(d, false); }
    }
    bare_row(.width = BARE_GROW, .height = BARE_GROW, .gap = 8, .pad = { 0, 8, 0, 8 }) {
        if (ui_coder_find_shown()) ui_coder_find_panel();   /* the folder search panel (ui_coder_find.c) */
        bare_column(.width = BARE_GROW, .height = BARE_GROW) {
            EdDoc *o = split_other();
            if (has_text(d) && !d->hex_on && coder_md_on(d->uid)) {      /* the preview takes the place of a second document */
                bare_row(.width = BARE_GROW, .height = BARE_GROW, .gap = 8) {
                    bare_column(.id = BARE_ID("coder_main"), .width = BARE_GROW, .height = BARE_GROW) { body(d, false); }
                    coder_md_draw(d->uid);
                }
            } else if (d && o) {
                bare_row(.width = BARE_GROW, .height = BARE_GROW, .gap = 8) {
                    bool left = W.other_left;
                    if (left) split_part(o);
                    bare_column(.id = BARE_ID("coder_main"), .width = BARE_GROW, .height = BARE_GROW) { body(d, false); }
                    if (!left) split_part(o);
                }
            } else if (d) body(d, false);
            else empty_workspace();
            coder_panel_draw();   /* the list of problems or places (ui_coder_lists.c) */
        }
    }
    ui_term_pane();   /* the terminal, when it is open: the folder does not show it now */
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
                .glass = L.glass_panel, .color = L.panel, .border = 1, .border_color = L.panel_edge,
                .shadow = L.panel_shadow, .animate = L.panel_anim, .pad = { 6, 4, 4, 4 },
                .a11y = { .role = BARE_ROLE_PANE, .label = "Editor" }) {
        workspace_body();
    }
}

/* ---- the sheets -------------------------------------------------------------------------------------------------- */

bool ui_coder_sheet_open(void) {
    return S.kind != SHEET_NONE || M.kind != MENU_C_NONE || Y.open || ui_coder_find_sheet_open() ||
           coder_saveas_shown() || coder_lists_sheet_open();
}

static void save_sheet(void);

/* The rows of a status line menu. */
typedef struct MenuRow {
    int type;                       /* 0: a choice, 1: a heading, 2: a line */
    char text[64];
    int cmd;                        /* the command of a choice, and its word */
    const char *arg;
    bool checked, enabled;
} MenuRow;

static int menu_rows(const EdDoc *d, MenuRow *r) {
    int n = 0;
    if (M.kind == MENU_C_ENCODING) {
        r[n++] = (MenuRow){ 1, "Save with encoding" };
        for (int i = 0; i < ENC_COUNT; i++) {
            if (!enc_usable(d, &ENC[i])) continue;
            EdFileInfo f = d->info;
            f.encoding = ENC[i].enc;
            f.bom = ENC[i].bom;
            f.code_page = ENC[i].enc == ED_ENC_ANSI ? plat_ansi_code_page() : 0;
            r[n] = (MenuRow){ 0, "", UC_CODER_ENCODING, ENC[i].arg, false, true };
            encoding_name(r[n].text, sizeof r[n].text, &f);
            r[n].checked = (d->info.encoding == ENC[i].enc || (ENC[i].enc == ED_ENC_UTF8 && d->info.encoding == ED_ENC_UNKNOWN)) &&
                           (ENC[i].enc == ED_ENC_ANSI || d->info.bom == ENC[i].bom);
            n++;
        }
        r[n++] = (MenuRow){ 2 };
        r[n++] = (MenuRow){ 1, "Reopen with encoding" };
        for (int i = 0; i < ENC_COUNT; i++) {
            if (ENC[i].bom && ENC[i].enc == ED_ENC_UTF8) continue;   /* a reopen as UTF-8 skips the BOM by itself */
            if (!enc_usable(d, &ENC[i])) continue;
            EdFileInfo f = d->info;
            f.encoding = ENC[i].enc;
            f.bom = ENC[i].enc != ED_ENC_UTF8;
            f.code_page = ENC[i].enc == ED_ENC_ANSI ? plat_ansi_code_page() : 0;
            r[n] = (MenuRow){ 0, "", UC_CODER_REOPEN, ENC[i].arg, false, !modified(d) && !untitled(d) };
            encoding_name(r[n].text, sizeof r[n].text, &f);
            n++;
        }
    } else {
        r[n++] = (MenuRow){ 1, "Line endings" };
        for (int i = 0; i < EOL_COUNT; i++) {
            r[n] = (MenuRow){ 0, "", UC_CODER_EOL, EOLS[i].arg, d->info.eol == EOLS[i].eol, true };
            snprintf(r[n].text, sizeof r[n].text, "%s", EOLS[i].label);
            n++;
        }
    }
    return n;
}

/* The menu of the encoding button or of the line-endings button. It opens above its button. */
static void status_menu(bool top) {
    EdDoc *d = by_uid(M.doc);
    if (!has_text(d) || !W.shown) { M.kind = MENU_C_NONE; return; }
    if (top && esc_now) { M.kind = MENU_C_NONE; W.focus_next = true; return; }
    M.frames++;
    MenuRow rows[16];
    int n = menu_rows(d, rows);
    if (top && M.frames > 1) {   /* the arrows and Enter */
        int dir = bare_key_pressed(BARE_KEY_DOWN) ? 1 : bare_key_pressed(BARE_KEY_UP) ? -1 : 0;
        if (dir) {
            int to = M.hot < 0 ? (dir > 0 ? -1 : n) : M.hot;
            for (int t = 0; t < n; t++) {
                to = (to + dir + n) % n;
                if (rows[to].type == 0 && rows[to].enabled) break;
            }
            M.hot = to;
        }
    }
    int chosen = -1;
    if (top && M.frames > 1 && M.hot >= 0 && M.hot < n && rows[M.hot].type == 0 && bare_key_pressed(BARE_KEY_ENTER))
        chosen = M.hot;
    bool outside = false, shown = M.frames > 1;
    BareRect at = M.kind == MENU_C_ENCODING ? M.enc_at : M.eol_at;
    float width = 260;
    float x = at.x < 8 ? 8 : at.x;
    if (x + width > app.win.x - 8) x = app.win.x - 8 - width;
    float y = at.y - M.h - 6;
    if (y < 8) y = at.y + at.h + 6;
    bare_stack(.id = BARE_ID("cm_scrim"), .position = BARE_ABSOLUTE, .width = BARE_GROW, .height = BARE_GROW,
               .color = BARE_RGBA(0, 0, 0, 1)) {
        if (bare_this().clicked && M.frames > 2) outside = true;
        bare_column(.id = BARE_IDI("cm_menu", M.seq & 4095u), .position = BARE_ABSOLUTE, .x = x, .y = y,
                    .a11y = { .role = BARE_ROLE_MENU, .label = M.kind == MENU_C_ENCODING ? "Encoding" : "Line endings" },
                    .min_width = width, .padding = 6, .gap = 1, .radius = L.liquid ? 18.0f : 8.0f,
                    .glass = L.liquid && shown ? L.glass_menu : (BareGlass){ 0 },
                    .color = L.liquid ? BARE_RGBA(0, 0, 0, 0) : L.bar, .border = 1, .border_color = L.edge,
                    .shadow = L.float_shadow, .opacity = shown ? 1.0f : BARE_ZERO, .scale = shown ? 1.0f : 0.92f,
                    .pivot = { 0.2f, 1.0f }, .offset = { 0, shown ? 0.0f : 10.0f }, .animate = L.ui) {
            M.h = bare_this().rect.h;
            for (int i = 0; i < n; i++) {
                const MenuRow *r = &rows[i];
                if (r->type == 2) { bare_box(.width = BARE_GROW, .height = 1, .color = L.hairline, .passthrough = true); continue; }
                if (r->type == 1) {
                    bare_row(.width = BARE_GROW, .pad = { 8, 12, 2, 12 }, .passthrough = true) {
                        bare_text(r->text, .font = app.font, .size = 11, .weight = BARE_SEMIBOLD, .color = L.faint,
                                  .nowrap = true, .shadow = L.text_shadow);
                    }
                    continue;
                }
                bool hot = i == M.hot;
                bare_row(.id = BARE_IDI("cm_item", (uint32_t)i), .width = BARE_GROW, .height = 32, .pad = { 0, 14, 0, 10 },
                         .gap = 10, .align = BARE_CENTER,
                         .a11y = { .role = BARE_ROLE_MENU_ITEM, .label = r->text, .checked = r->checked,
                                   .disabled = !r->enabled, .focused = hot },
                         .radius = L.liquid ? 10.0f : 4.0f, .color = hot ? L.hover : BARE_CLEAR,
                         .hover = { .color = r->enabled ? L.hover : BARE_CLEAR }, .animate = L.fast) {
                    if (bare_this().clicked && r->enabled && shown) chosen = i;
                    bare_box(.width = 16, .height = 16, .passthrough = true);
                    if (r->checked) {
                        bare_stack(.position = BARE_ABSOLUTE, .x = 10, .y = 8, .width = 16, .height = 16,
                                   .align = BARE_CENTER, .passthrough = true) {
                            ui_icon(IC_CHECK, 12, L.accent);
                        }
                    }
                    bare_text(r->text, .font = app.font, .size = L.font, .color = r->enabled ? L.text : L.faint,
                              .nowrap = true, .shadow = L.text_shadow);
                }
            }
        }
    }
    if (chosen >= 0) {
        MenuRow r = rows[chosen];
        M.kind = MENU_C_NONE;
        W.focus_next = true;
        ui_cmd_run(r.cmd, active_tab(), &r.arg, 1, NULL, 0);
    } else if (outside) {
        M.kind = MENU_C_NONE;
        W.focus_next = true;
    }
}

void ui_coder_sheet(void) {
    coder_hover_draw();
    coder_complete_draw();
    if (coder_lists_sheet_open()) coder_lists_sheet(!S.kind && !coder_saveas_shown());
    /* the review and result sheets of the folder search, the symbol picker, then the save sheets on top */
    if (ui_coder_find_sheet_open()) ui_coder_find_sheet(!S.kind && !Y.open);
    if (Y.open) picker(!S.kind);
    if (M.kind) status_menu(!S.kind && !Y.open);
    if (coder_saveas_shown()) coder_saveas_sheet(!S.kind);
    if (S.kind) save_sheet();
}

static void save_sheet(void) {
    EdDoc *d = S.kind == SHEET_WINDOW ? NULL : by_uid(S.doc);
    if (S.kind != SHEET_WINDOW && !d) { S.kind = SHEET_NONE; return; }
    char title[NAME_MAX_U8 + 200];
    const char *b1 = NULL, *b2 = NULL;   /* the first and second buttons; Cancel is always there */
    if (S.kind == SHEET_DOC) {
        snprintf(title, sizeof title, "Save the changes to \"%s\"?", d->name);
        b1 = "Save", b2 = "Don't save";
    } else if (S.kind == SHEET_WINDOW) {
        int n = ui_coder_unsaved();
        if (!n) { S.kind = SHEET_NONE; bare_window_close(); return; }
        if (n == 1) snprintf(title, sizeof title, "1 document has unsaved changes.");
        else snprintf(title, sizeof title, "%d documents have unsaved changes.", n);
        b1 = "Save all", b2 = "Don't save";
    } else if (S.kind == SHEET_GONE) {
        snprintf(title, sizeof title, "\"%s\" is no longer on the disk.", d->name);
        b1 = "Save again";
    } else if (S.kind == SHEET_ENCODING) {
        char enc[64];
        encoding_name(enc, sizeof enc, &d->info);
        snprintf(title, sizeof title, "\"%s\" has characters that %s can't store. The first one is on line %d.",
                 d->name,
                 enc, S.bad_line + 1);
        b1 = "Save as UTF-8";
    } else {
        snprintf(title, sizeof title, "\"%s\" changed on disk after you opened it.", d->name);
        b1 = "Overwrite";
    }
    bool risky = S.kind == SHEET_CHANGED || S.kind == SHEET_GONE || S.kind == SHEET_ENCODING;   /* Enter is not a yes */
    int pressed = 0;   /* 1, 2, 3: Cancel */
    if (esc_now) pressed = 3;   /* also when a button has the focus (Bare uses that Escape to remove it) */
    else if (!bare_focused() && bare_key_pressed(BARE_KEY_ENTER) && !risky) pressed = 1;
    bare_stack(.id = BARE_ID("coder_scrim"), .position = BARE_ABSOLUTE, .width = BARE_GROW, .height = BARE_GROW,
               .a11y = { .role = BARE_ROLE_DIALOG, .label = title }, .align = BARE_CENTER,
               .color = BARE_RGBA(0, 0, 0, L.liquid ? 60 : 110)) {
        bare_column(.id = BARE_ID("coder_sheet"), .width = 480, .padding = 22, .gap = 16, .radius = L.liquid ? 26.0f : 8.0f,
                    .glass = L.liquid ? L.glass_menu : (BareGlass){ 0 }, .color = L.liquid ? BARE_CLEAR : L.bar,
                    .border = 1, .border_color = L.edge, .shadow = L.float_shadow, .animate = L.ui) {
            ui_icon(risky ? IC_WARN : IC_SAVE, 20, L.accent);
            bare_text(title, .font = app.font, .size = 16, .weight = BARE_SEMIBOLD, .color = L.text,
                      .shadow = L.text_shadow);
            bare_row(.width = BARE_GROW, .gap = 8, .justify = BARE_END) {
                if (b2 && ui_button(BARE_ID("coder_b2"), 0, b2, true, false).clicked) pressed = 2;
                if (ui_button(BARE_ID("coder_cancel"), 0, "Cancel", true, false).clicked) pressed = 3;
                if (ui_button(BARE_ID("coder_b1"), 0, b1, true, !risky).clicked) pressed = 1;
            }
        }
    }
    if (!pressed) return;
    int kind = S.kind, then = S.then, bad_line = S.bad_line, bad_col = S.bad_col;
    S.kind = SHEET_NONE;
    W.focus_next = W.shown;     /* the editor of the workspace gets the focus again */
    if (pressed == 3) {         /* Cancel: the changes stay */
        if (kind == SHEET_ENCODING && has_text(d)) {   /* the caret goes to the first character that does not fit */
            int lines = bare_doc_lines(d->doc);
            if (bad_line >= lines) bad_line = lines - 1;
            if (bad_line < 0) bad_line = 0;
            int len = 0;
            bare_doc_line(d->doc, bad_line, &len);
            if (bad_col > len) bad_col = len;
            if (bad_col < 0) bad_col = 0;
            BareTextPos at = { bad_line, bad_col };
            bring(d);
            bare_doc_select(d->doc, at, at);
            W.focus_next = true;
        }
        return;
    }
    if (kind == SHEET_DOC) {
        if (pressed == 2) close_doc(d);
        else if (save_doc(d, false, THEN_CLOSE) == SAVE_DONE) close_doc(d);
    } else if (kind == SHEET_WINDOW) {
        if (pressed == 2) { W.discard = true; bare_window_close(); }
        else save_all(THEN_WINDOW);
    } else {   /* Overwrite, Save again, Save as UTF-8 */
        if (kind == SHEET_ENCODING && S.to) {       /* Save as: the new file, never the one of before */
            wchar_t *to = S.to;
            EdFileInfo was = d->info;
            S.to = NULL;
            d->info.encoding = ED_ENC_UTF8;
            d->info.bom = false;
            d->info.code_page = 0;
            int r = coder_save_to(d->uid, to, then);
            free(to);
            if (r == SAVE_DONE) coder_saveas_then(d->uid, then);
            else d->info = was;
            return;
        }
        if (kind == SHEET_ENCODING) {
            EdFileInfo *i = &d->info;
            i->encoding = ED_ENC_UTF8;
            i->bom = false;
            i->code_page = 0;
            format_update(d);
        }
        if (save_doc(d, kind != SHEET_ENCODING, then) != SAVE_DONE) return;
        coder_saveas_then(d->uid, then);
    }
}
