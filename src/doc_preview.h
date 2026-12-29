#pragma once
#include <stdint.h>
#include <wchar.h>

enum { DOC_EDGE = 1024, DOC_TEXT = 2048 };
/* What the document says about itself. 0 and "" mean not known. The helper sends it first. Then a DocReply with the picture
 * or the text can follow. */
typedef struct DocFacts {
    uint32_t pages, slides, sheets, words;
    uint32_t secret;               /* 1: the document needs a password */
    float width, height;           /* the page of a PDF, in points (1/72 inch) */
    char title[256], author[256];
} DocFacts;
typedef struct DocReply {
    uint32_t width, height, bytes; /* zero dimensions mean a UTF-8 excerpt */
} DocReply;

#ifdef CONQUEROR_DOC_PREVIEW
#include "bare.h"
#include "facts.h"
typedef struct DocPreview {
    BareImage image;
    char text[DOC_TEXT];
    Facts facts;
    int page, pages;               /* the page that the user wants (from 0), and the pages of the PDF that can show (0: none) */
} DocPreview;
const DocPreview *doc_preview(const wchar_t *path, uint64_t size, uint64_t modified);
/* The preview that is there now, when it is for this path. It starts nothing. */
const DocPreview *doc_preview_peek(const wchar_t *path);
void doc_preview_go(int page);     /* shows a different page of the PDF. The last page stays until the new one is there. */
void doc_preview_clear(void);
#endif
