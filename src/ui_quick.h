/* ui_quick.h: Quick look (Space), the metadata sheet (EXIF and ID3) and the batch image convert
 * (docs/plans/m14-quick-look.md). The commands :look, :meta, :image convert and :image resize run here. */
#ifndef CONQUEROR_UI_QUICK_H
#define CONQUEROR_UI_QUICK_H

#include "app.h"

/* True while Quick look or one of its sheets is open (app_sheet_open). */
bool ui_quick_open_now(void);
/* The keys of Quick look: Space and Esc close it, the arrows go to the next item, Enter opens the item. Call before
 * the other keys; true when it took the keys of this frame. */
bool ui_quick_keys(void);
/* Draws Quick look and its sheets (ui_overlays). */
void ui_quick_sheet(void);
/* Stops the sound, unloads the preview handler and stops a convert that runs (at exit). */
void ui_quick_quit(void);
/* The sheet shows a document of doc_preview.c, so the preview pane must not clear it. */
bool ui_quick_shows_doc(void);
#ifdef CONQUEROR_DOC_PREVIEW
#include "doc_preview.h"
/* The document preview for a pane. Quick look has the one helper while it shows a document, so a pane does not take it. */
const DocPreview *ui_doc_preview(const wchar_t *path, uint64_t size, uint64_t mtime);
/* The buttons for the pages of a PDF, when it has more than one. where: a number for each place that draws them. */
void ui_doc_pages(const DocPreview *doc, int where);
#endif
/* UC_QUICK, UC_META, UC_RATE, UC_IMAGE_CONVERT and UC_IMAGE_RESIZE. items: the items of the command (the selection when
 * there is no menu or path). */
bool ui_quick_run(int id, Tab *t, const char *const *argv, int argc, const wchar_t *const *items, int n);

#endif
