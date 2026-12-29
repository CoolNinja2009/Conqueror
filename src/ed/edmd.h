/* edmd.h: Markdown as blocks for a preview: headings, paragraphs, lists, quotes, code, tables and rules, with bold,
 * italic, code, struck text and links in them. It is a simple reader of the usual forms, not all of CommonMark. HTML tags
 * have no effect. No Bare, no Windows. */
#ifndef CONQUEROR_EDMD_H
#define CONQUEROR_EDMD_H

#include "edfile.h"

typedef enum EdMdKind { ED_MD_TEXT, ED_MD_HEADING, ED_MD_ITEM, ED_MD_CODE, ED_MD_RULE, ED_MD_ROW } EdMdKind;
enum { ED_MD_BOLD = 1, ED_MD_ITALIC = 2, ED_MD_MONO = 4, ED_MD_STRUCK = 8, ED_MD_LINK = 16, ED_MD_IMAGE = 32 };

typedef struct EdMdSpan {
    const char *text;                   /* NUL-terminated */
    const char *url;                    /* ED_MD_LINK and ED_MD_IMAGE, or NULL */
    uint8_t style;
    int cell;                           /* ED_MD_ROW: the column */
} EdMdSpan;

typedef struct EdMdBlock {
    EdMdKind kind;
    int line, lines;                    /* where it is in the text */
    int level;                          /* a heading: 1 to 6; else how deep it is in lists, from 0 */
    int quote;                          /* how deep it is in quotes */
    char mark[12];                      /* ED_MD_ITEM: "\xE2\x80\xA2" or "3." */
    int task;                           /* ED_MD_ITEM: 1 done, 0 open, -1 no task */
    bool head;                          /* ED_MD_ROW: the first row of the table */
    int cells;                          /* ED_MD_ROW: the columns of the table */
    const char *code;                   /* ED_MD_CODE: the text, else NULL */
    int span, spans;                    /* in EdMd.spans */
} EdMdBlock;

typedef struct EdMd {
    EdMdBlock *blocks;
    int count, cap;
    EdMdSpan *spans;
    int nspans, scap;
    void *text;                         /* the memory of all strings */
    long left;                          /* how many bytes the search for the ends of styles can still read */
} EdMd;

/* Always free it. A text over 1 MB gives only its first part. */
void edmd_parse(EdMd *m, const EdText *t);
void edmd_free(EdMd *m);

#endif
