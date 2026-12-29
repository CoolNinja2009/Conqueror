/* edsyntax.h: languages, syntax colours and symbols with tree-sitter (docs/plans/m10-code-editor.md, section 2.6).
 *
 * All tree-sitter work is on the caller's thread (the UI thread), in small parts with a time budget. The parser
 * reads the document through EdText and does not copy it. A document larger than ED_SYNTAX_MAX gets no colours.
 * All EdSyntax objects share the compiled queries, so use them on one thread only.
 *
 * Use:
 *  1. edsyntax_new(edlang_for(name, first_line)).
 *  2. After each change of the document, edsyntax_edit (or edsyntax_reset when the whole text changed).
 *  3. In each frame, edsyntax_work(s, text, 4). It returns true while work is left.
 *  4. To draw a line, edsyntax_spans. edsyntax_version changes when the spans can change. */
#ifndef CONQUEROR_EDSYNTAX_H
#define CONQUEROR_EDSYNTAX_H

#include "edfile.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Tokens. The UI gives each token a colour. */
typedef enum EdTok {
    ED_TOK_PLAIN,
    ED_TOK_KEYWORD,
    ED_TOK_STRING,
    ED_TOK_COMMENT,
    ED_TOK_NUMBER,
    ED_TOK_TYPE,
    ED_TOK_FUNCTION,
    ED_TOK_CONSTANT,
    ED_TOK_PROPERTY,
    ED_TOK_OPERATOR,
    ED_TOK_PUNCTUATION,
    ED_TOK_TAG,
    ED_TOK_ATTRIBUTE,
    ED_TOK_ESCAPE,
    ED_TOK_VARIABLE_BUILTIN,
    ED_TOK_HEADING,
    ED_TOK_EMPHASIS,
    ED_TOK_STRONG,
    ED_TOK_LINK,
    ED_TOK_RAW,
    ED_TOK_COUNT
} EdTok;

/* A run of one token in a line: bytes [start, end). */
typedef struct EdSpan { int start, end; uint8_t tok; } EdSpan;

/* A symbol (a definition) of a document. */
typedef struct EdSymbol {
    char name[64];                     /* UTF-8, cut at a character boundary */
    char kind[16];                     /* "function", "class", "heading", "key", ... */
    int line, col;                     /* the start of the name; col in bytes */
} EdSymbol;

#define ED_SPAN_LINES 128              /* lines in one block of the span cache */

typedef struct EdLang EdLang;

/* The language of a file: by the extension of name (UTF-8), then by a "#!" first line. NULL: plain text. */
const EdLang *edlang_for(const char *name, const char *first_line);
const EdLang *edlang_by_name(const char *name);   /* "C", "Python", ...; NULL when unknown */
int           edlang_count(void);
const EdLang *edlang_at(int i);
const char   *edlang_name(const EdLang *l);      /* "C++" */
const char   *edlang_comment(const EdLang *l);   /* the line comment ("//"), or NULL */
const char   *edlang_pairs(const EdLang *l);     /* pairs of characters: "()[]{}\"\"" */

typedef struct EdSyntax EdSyntax;

/* NULL when lang is NULL or the grammar does not load. */
EdSyntax *edsyntax_new(const EdLang *lang);
void      edsyntax_free(EdSyntax *s);
const EdLang *edsyntax_lang(const EdSyntax *s);
/* The whole text changed: the next work parses it from the start. */
void      edsyntax_reset(EdSyntax *s);
/* One change of the text. t is the text after the change. Lines and columns are from 0, columns in bytes. The
 * byte counts count a line break as 1. */
void      edsyntax_edit(EdSyntax *s, const EdText *t, int start_line, int start_col, int old_end_line,
                        int old_end_col, int new_end_line, int new_end_col, size_t old_bytes, size_t new_bytes);
/* Parses for budget_ms at most. True: work is left (call again in the next frame). */
bool      edsyntax_work(EdSyntax *s, const EdText *t, double budget_ms);
/* Changes when the spans can change (a new tree, an edit). */
uint64_t  edsyntax_version(const EdSyntax *s);
/* True when the document is larger than ED_SYNTAX_MAX (no spans). */
bool      edsyntax_too_large(const EdSyntax *s);
/* The spans of one line, in order. Returns their count (cap at most). */
/* A tree is there: edsyntax_spans can tell what a text is. */
bool      edsyntax_known(const EdSyntax *s);
int       edsyntax_spans(EdSyntax *s, const EdText *t, int line, EdSpan *out, int cap);
/* The symbols of the document, in the order of their lines. Returns their count (cap at most). */
int       edsyntax_symbols(EdSyntax *s, const EdText *t, EdSymbol *out, int cap);

/* The same symbols over several frames. A scan keeps its own copy of the tree, so it is safe when s changes or is
 * freed; the result is then not correct, and edsyntax_scan_step tells it. */
typedef struct EdSymbolScan EdSymbolScan;
/* Starts a scan of the tree of s. NULL: no tree, no symbol query, or no memory. */
EdSymbolScan *edsyntax_scan_new(EdSyntax *s);
/* Collects symbols into out for budget_ms at most. *count is the number in out (0 at the start). Returns 1 when
 * work is left, 0 when the scan is complete (out is in the order of edsyntax_symbols), and -1 when s or its text
 * changed after edsyntax_scan_new (free the scan and start a new one). */
int       edsyntax_scan_step(EdSymbolScan *sc, const EdSyntax *s, const EdText *t, EdSymbol *out, int cap, int *count,
                             double budget_ms);
void      edsyntax_scan_free(EdSymbolScan *sc);

/* A range of lines that can fold: count lines after line. head: the first line of the function, the class or the section
 * that the range is the body of, or -1. */
typedef struct EdFold { int line, count, head; } EdFold;
typedef struct EdFoldScan EdFoldScan;
/* The folds of the tree, one for each first line, sorted. The use is the same as for EdSymbolScan. */
EdFoldScan *edsyntax_folds_new(EdSyntax *s);   /* NULL: no tree */
int         edsyntax_folds_step(EdFoldScan *sc, const EdSyntax *s, const EdText *t, double budget_ms);
const EdFold *edsyntax_folds(const EdFoldScan *sc, int *count);   /* complete after a step that returned 0 */
void        edsyntax_folds_free(EdFoldScan *sc);
/* For a text without a tree: a line and the lines below it that have more indent. Returns the count (cap at most). */
int         edsyntax_indent_folds(const EdText *t, int tab, EdFold *out, int cap);

/* Frees the compiled queries that all EdSyntax objects share (at the end of the program). */
void      edsyntax_release_all(void);

#endif
