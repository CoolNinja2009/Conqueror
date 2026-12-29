/* ui_coder.h: what the files of the code editor share. ui_coder.c owns the documents. The other files (ui_coder_*.c)
 * see a document as a CoderDoc and keep their own data by its uid. Not for files outside the editor (see app.h). */
#ifndef CONQUEROR_UI_CODER_H
#define CONQUEROR_UI_CODER_H

#include "app.h"
#include "ed/edfile.h"
#include "ed/edrecover.h"
#include "ed/edsyntax.h"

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
void coder_show(uint32_t uid);                  /* the workspace shows the document */
bool coder_escape(void);                        /* Escape went down in this frame, also when a field took it */

/* ---- Save as (ui_coder_saveas.c) ---- */
enum { SAVE_DONE, SAVE_ASKED, SAVE_FAILED };
int  coder_save_to(uint32_t uid, const wchar_t *path);   /* SAVE_DONE: the document is the document of that file now */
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

#endif
