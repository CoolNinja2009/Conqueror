/* ui_coder.h: what the files of the code editor share. ui_coder.c owns the documents. The other files (ui_coder_*.c)
 * see a document as a CoderDoc and keep their own data by its uid. Not for files outside the editor (see app.h). */
#ifndef CONQUEROR_UI_CODER_H
#define CONQUEROR_UI_CODER_H

#include "app.h"
#include "ed/edfile.h"
#include "ed/edlsp.h"
#include "ed/edmarks.h"
#include "ed/edrecover.h"
#include "ed/edsyntax.h"
#include "ed/edwords.h"

#ifndef ELL
#define ELL "\xE2\x80\xA6"          /* the ellipsis of the wording note */
#endif

/* A view of one document. The pointers are valid until the end of the call that got them. */
typedef struct CoderDoc {
    uint32_t uid;
    const wchar_t *path;            /* L"": a new document, or a comparison */
    const char *name;
    BareDoc *doc;                   /* NULL: no text (not loaded, binary, too large) */
    EdText text;                    /* valid when doc is set */
    EdSyntax *syn;
    const EdLang *lang;
    EdIndent indent;
    EdFileInfo info;
    uint32_t changes;               /* goes up with each change of the text or of the format */
    bool loaded, modified;
    bool read_only;
    bool compare;                   /* a comparison: no file */
    bool copy;                      /* a copy from an archive */
    bool untitled;                  /* a new document without a file */
    bool preview;                   /* the document of the preview pane, outside the workspace */
    BareId id;                      /* the element of its text area */
} CoderDoc;

int  coder_count(void);                         /* all documents: the workspace, then the preview's own */
bool coder_at(int i, CoderDoc *out);
bool coder_doc(uint32_t uid, CoderDoc *out);    /* false: closed */
bool coder_current(CoderDoc *out);              /* the document that the commands act on */
bool coder_visible(CoderDoc *out);              /* the document on the screen */
bool coder_find(const wchar_t *path, CoderDoc *out);

/* Makes the text of the document the same as text, as one undo step that changes only the part that differs. The
 * caret stays on its line. */
bool coder_put_text(uint32_t uid, const char *text, size_t len);
/* Opens the text of a record as a document with changes (r is owned now). The file is read first: Undo gives the text
 * of the file. */
void coder_restore(EdRecord *r);
/* Gives the focus to the text of the document on the screen. */
void coder_focus_text(void);
BareColor coder_card_color(void);               /* a card over the text: the text below does not show through */
void coder_show(uint32_t uid);                  /* the workspace shows the document */
bool coder_escape(void);                        /* Escape went down in this frame, also when a field took it */

/* ---- Save as (ui_coder_saveas.c) ---- */
enum { SAVE_DONE, SAVE_ASKED, SAVE_FAILED };
int  coder_save_to(uint32_t uid, const wchar_t *path, int then);   /* SAVE_DONE: the document is the document of that file now */
void coder_saveas_then(uint32_t uid, int then);          /* continues what asked for the save (then: THEN_*) */
void coder_saveas_open(uint32_t uid, int then);
bool coder_saveas_run(uint32_t uid, const wchar_t *to);  /* to: a path or a name. A file that is there asks first */
bool coder_saveas_shown(void);
void coder_saveas_sheet(bool top);

/* ---- crash recovery (ui_coder_recover.c) ---- */
void coder_recover_init(void);
void coder_recover_frame(void);                 /* writes copies, and gives back the text of a run that ended */
void coder_recover_restored(uint32_t uid, EdRecord *r);   /* the text of the record is in the document (r is owned) */
void coder_recover_quit(bool discard);          /* before the documents go. discard: the user said "Don't save" */

/* ---- the completion list (ui_coder_complete.c) ---- */
void coder_complete_init(void);
void coder_complete_quit(void);
bool coder_complete_on(void);
void coder_complete_set(bool on);
void coder_complete_want(void);                 /* Ctrl+Space: opens the list at the next frame of the text area */
bool coder_complete_shown(void);
void coder_complete_close(void);
bool coder_complete_key(int key, int mods);     /* BareEditor.key: true when the list took the key */
void coder_complete_after(uint32_t uid);        /* after the text area of the document ran */
void coder_complete_refresh(uint32_t uid);      /* the answer of the server is here */
void coder_complete_draw(void);

/* ---- the language servers (ui_coder_lsp.c) ---- */
/* An entry of the server for the completion list. */
typedef struct CoderCompletion {
    const char *label, *filter, *detail, *insert;   /* insert NULL: the label */
    int order;                      /* 0 to 40: the order of the server as a part of the score */
} CoderCompletion;
int  coder_lsp_complete_items(uint32_t uid, CoderCompletion *out, int i);   /* out NULL: the number of entries */
void coder_lsp_complete_ask(uint32_t uid, BareTextPos at, int start);
bool coder_lsp_complete_again(uint32_t uid);    /* the last answer was not complete: ask for each letter */
void coder_lsp_complete_stop(void);
bool coder_lsp_on(uint32_t uid);                /* a server gives entries for this document */
bool coder_lsp_trigger(uint32_t uid, char c);   /* the server gives entries after this character */
/* Puts entry i into the text, from start to the caret. False: the caller does it. */
bool coder_lsp_complete_apply(uint32_t uid, int i, BareTextPos start, BareTextPos caret);

typedef enum CoderServerState {
    CODER_SERVER_NONE, CODER_SERVER_MISSING, CODER_SERVER_ASK, CODER_SERVER_STARTING, CODER_SERVER_READY, CODER_SERVER_FAILED
} CoderServerState;
typedef struct CoderServer {
    CoderServerState state;         /* ASK: the server is on this PC, and the user did not trust the folder yet */
    const char *name, *why;
    const wchar_t *root;
    bool busy;
    int errors, warnings;
} CoderServer;
typedef struct CoderNote { int line, col, end; int severity; char *text; } CoderNote;   /* 1: error, 2: warning, 3 and 4: less */

void coder_lsp_frame(void);
void coder_lsp_quit(void);
void coder_lsp_state(uint32_t uid, CoderServer *out);
void coder_lsp_restart(uint32_t uid);
void coder_lsp_saved(uint32_t uid);
void coder_lsp_edited(uint32_t uid, const BareDocChange *c);
const CoderNote *coder_lsp_notes(uint32_t uid, int *count);
const BareLineNote *coder_lsp_lines(uint32_t uid, int *count);   /* the same for BareEditor.notes */
bool coder_trusted(const wchar_t *root);
void coder_trust(const wchar_t *root, bool on);

bool coder_lsp_can_hover(uint32_t uid);
void coder_lsp_hover(uint32_t uid, BareTextPos at);
void coder_lsp_hover_stop(void);
bool coder_lsp_definition(uint32_t uid);        /* of the name at the caret */
bool coder_lsp_references(uint32_t uid);
bool coder_lsp_can_rename(uint32_t uid);        /* says the reason when it can't */
bool coder_lsp_rename(uint32_t uid, BareTextPos at, const char *to);
bool coder_lsp_rename_knows(uint32_t uid, int version);
void coder_lsp_file_changed(const wchar_t *path);      /* Conqueror wrote a file that is not open */
bool coder_lsp_can_format(uint32_t uid);
/* limit: ms, 0 for the usual time. done NULL: a message tells about a failure. */
bool coder_lsp_format(uint32_t uid, uint32_t limit, void (*done)(uint32_t uid, bool ok));
/* The edits of a server as one step of Undo. utf8: the unit of their columns is the byte. */
bool coder_apply_edits(uint32_t uid, const EdLspEdit *e, int n, bool utf8);

/* ---- the lists, the sheets and the card for the servers (ui_coder_lists.c) ---- */
void coder_hover_text(uint32_t uid, BareTextPos at, const char *text);      /* the answer of the server ("": none) */
void coder_hover_after(uint32_t uid);           /* after the text area of the document ran */
void coder_hover_at_caret(uint32_t uid);
void coder_hover_draw(void);
bool coder_hover_key(int key);                  /* a key ends the card at the caret; true: it was Escape */
void coder_places_show(const char *title, EdLspPlace *v, int n, bool utf8); /* v is owned now */
void coder_problems_toggle(void);
bool coder_problem_go(uint32_t uid, int dir);   /* 1: the next problem, -1: the one before */
void coder_panel_draw(void);                    /* below the text */
void coder_trust_open(uint32_t uid);
void coder_rename_open(uint32_t uid);
void coder_rename_failed(const char *why);
void coder_rename_review(const char *to, EdLspFile *v, int n, bool utf8);   /* v is owned now */
bool coder_lists_sheet_open(void);
void coder_lists_sheet(bool top);
void coder_lists_frame(void);
void coder_lists_quit(void);

/* ---- folds, lines at the top and bookmarks (ui_coder_fold.c) ---- */
void coder_fold_init(void);
void coder_fold_quit(void);
const BareFold *coder_folds(uint32_t uid, int *n);              /* some work in each frame */
int  coder_sticky(void *user, const BareDoc *doc, int line, int *out, int cap);    /* a BareStickyLines; user: the uid */
bool coder_sticky_on(void);
void coder_sticky_toggle(void);
void coder_fold_edited(uint32_t uid, const BareDocChange *c);
void coder_fold_saved(uint32_t uid);
void coder_fold_here(uint32_t uid, bool open);                  /* at the caret */
void coder_fold_all(uint32_t uid, bool open);
const int *coder_pins(uint32_t uid, int *n);                    /* the lines with a bookmark */
void coder_pin_toggle(uint32_t uid);
bool coder_pin_go(uint32_t uid, int dir);
void coder_pins_show(void);

/* ---- before a save, and .editorconfig (ui_coder_format.c) ---- */
void coder_format_init(void);
void coder_format_frame(void);
void coder_format_quit(void);
void coder_config_read(uint32_t uid);           /* the .editorconfig files of the document, on a worker */
void coder_tidy(uint32_t uid);                  /* spaces at line ends and the last new line, as the settings say */
bool coder_format_first(uint32_t uid, bool force, int then);    /* true: the save goes on after the format */
bool coder_format_toggle(int what);             /* 0: format, 1: spaces, 2: new line. Returns the new value */
void coder_save_after_format(uint32_t uid, bool force, int then);   /* in ui_coder.c */
void coder_set_indent(uint32_t uid, EdIndent in);

/* ---- git blame of the line, and Run file (ui_coder_blame.c) ---- */
void coder_blame_init(void);
void coder_blame_quit(void);
bool coder_blame_on(void);
void coder_blame_toggle(void);
void coder_blame_frame(uint32_t uid, const EdMark *m, int n, bool settled, const wchar_t *root, const char *oid, const char *rel);
const char *coder_blame_text(uint32_t uid);     /* "" none */
const BareLineNote *coder_notes(uint32_t uid, int *n);          /* with those of the language server */
bool coder_run_file(uint32_t uid);              /* the file on the disk, in the terminal pane */
void coder_run_frame(void);

/* ---- the preview of Markdown (ui_coder_md.c) ---- */
void coder_md_init(void);
void coder_md_quit(void);
bool coder_md_on(uint32_t uid);
bool coder_md_toggle(uint32_t uid);
void coder_md_draw(uint32_t uid);

/* ---- places (ui_coder.c) ---- */
void coder_mark_place(void);                    /* Back returns to the place of the caret now */
bool coder_back(void);
void coder_go(uint32_t uid, int line, int col, int len);
void coder_go_path(const wchar_t *path, int line, int col, int len, bool utf16);   /* utf16: the unit of col and len */

#endif
