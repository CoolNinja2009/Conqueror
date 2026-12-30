/* edmarks.h: the changed lines of a document (docs/plans/m28-ui-upgrade.md). The code editor and the preview show
 * them at the line numbers, in the minimap and in the overview strip.
 *
 * An EdMarks object belongs to one document. It has a hash of each line now, and one of two bases:
 *  - the text when the document was opened, and
 *  - the bytes of the file in the last commit, when the caller gives them (edmarks_commit).
 * An edit hashes only its own lines and moves the marks at once. A thread then compares the lines with the base
 * (eddiff.h). The object starts one thread at a time and never waits for it. No Bare, no Windows. */
#ifndef CONQUEROR_EDMARKS_H
#define CONQUEROR_EDMARKS_H

#include "edfile.h"

typedef enum EdMarkKind { ED_MARK_ADDED, ED_MARK_CHANGED, ED_MARK_DELETED } EdMarkKind;
/* count lines from line. ED_MARK_DELETED: count is 0, and the lines were between line - 1 and line. base: the number of
 * lines of the base that are not there any more. */
typedef struct EdMark { int line, count; EdMarkKind kind; int base; } EdMark;

/* ---- pure functions -------------------------------------------------------------------------------------------- */

/* The marks that change the lines of base into the lines of now. Returns their number (a heap array in *out, sorted,
 * without overlaps), -1 when there is no memory. */
int edmarks_find(const uint64_t *base, int bn, const uint64_t *now, int n, EdMark **out);
/* Moves the marks after an edit: the lines first .. old_last became first .. new_last. Returns the new number. */
int edmarks_shift(EdMark *m, int n, int first, int old_last, int new_last);
/* The mark after (dir 1) or before (dir -1) a line. After the last one the first one follows. -1: no marks. */
int edmarks_next(const EdMark *m, int n, int line, int dir);
/* The line of the base that a line is, or -1 for a new or a changed line. */
int edmarks_base_line(const EdMark *m, int n, int line);
/* The hashes of the lines of a file (a heap array, *n lines). NULL when the bytes are not text, are a pointer of
 * Git LFS, or when there is no memory. code_page: for a text that is not Unicode. */
uint64_t *edmarks_hash(const void *bytes, size_t len, uint32_t code_page, int *n);

/* ---- the marks of a document ----------------------------------------------------------------------------------- */

typedef struct EdMarks EdMarks;
/* The text now becomes the first base. NULL when there is no memory. */
EdMarks *edmarks_new(const EdText *t);
void     edmarks_free(EdMarks *m);
/* The text changed: the lines first .. old_last became first .. new_last. */
void     edmarks_edit(EdMarks *m, const EdText *t, int first, int old_last, int new_last);
/* The whole text changed. The bases stay. */
void     edmarks_reset(EdMarks *m, const EdText *t);
/* The bytes of the file in the last commit (the object owns them now, free() releases them). NULL: there is no such
 * file, so the text at the open is the base. */
void     edmarks_commit(EdMarks *m, char *bytes, size_t len, uint32_t code_page);
/* True when the marks tell the changes since the last commit, false for the changes since the open. */
bool     edmarks_from_commit(const EdMarks *m);
/* The marks are for the text as it is now. */
bool     edmarks_settled(const EdMarks *m);
/* Call it in each frame. It starts a comparison and takes its result. True when the marks changed. *wait_ms gets the
 * time until the next call is necessary, -1 for none. */
bool     edmarks_tick(EdMarks *m, uint64_t now_ms, int *wait_ms);
const EdMark *edmarks_get(const EdMarks *m, int *n);

#endif
