/* docsearch.h: the documents of a content search: PDF, Office and OpenDocument files (docs/plans/m23-document-search.md).
 *
 * The caller (fs.c) walks the folder and gives the documents. Threads read their text from the cache (doccache.h) or
 * through ConquerorDoc.exe, which reads one file after another in its own process. One rg gets all text on its
 * standard input, so documents and text files have the same rules for the words. */
#ifndef CONQUEROR_DOCSEARCH_H
#define CONQUEROR_DOCSEARCH_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <wchar.h>
#include "rgline.h"

typedef struct DocItem {
    wchar_t *rel;                          /* the path below the root, from malloc */
    uint64_t size, written;
    uint32_t attrs;                        /* PLAT_ATTR_* */
} DocItem;

typedef struct DocItems { DocItem *v; int n, cap; } DocItems;
bool docitems_add(DocItems *d, const wchar_t *rel, int len, uint64_t size, uint64_t written, uint32_t attrs);
void docitems_free(DocItems *d);

/* By the extension only. */
bool docsearch_is_document(const wchar_t *name);
/* The extensions ("pdf"), up to NULL. */
extern const char *const docsearch_extensions[];
/* False when ConquerorDoc.exe is not next to this program. */
bool docsearch_available(void);

typedef struct DocHit {
    const DocItem *item;
    const RgMatch *first;                  /* the first match. first->line_no has no meaning */
    int hits;                              /* matching lines */
    char kind;                             /* DOC_MARK_* of the first match, 0: the format has no places */
    const char *place;                     /* "12", or the name of the sheet */
} DocHit;

typedef struct DocSearchSpec {
    const wchar_t *root, *rg;
    const char *pattern;
    bool regex;
    bool cache;                            /* use and fill the text cache */
    bool online;                           /* the user agreed to download files that are only online */
    bool all;                              /* the items are all documents below the root, so the cache can remove others */
    void (*hit)(void *ctx, const DocHit *h);   /* on a thread of the search, one call at a time */
    void *ctx;
    const wchar_t *helper;                 /* tests: another program. NULL: ConquerorDoc.exe */
    uint32_t hard_ms;                      /* tests: the time for one document. 0: the usual limits */
} DocSearchSpec;

typedef struct DocSearch DocSearch;
/* Takes the items (also when it fails). */
DocSearch *docsearch_new(const DocSearchSpec *spec, DocItems *items);
void docsearch_run(DocSearch *d);          /* returns when all documents are done, or after a stop */
void docsearch_stop(DocSearch *d);         /* any thread: ends the helpers and rg, and returns at once */
void docsearch_free(DocSearch *d);         /* after docsearch_run returned */
/* read: documents that are done. unread: documents without text, or with a part of it. from_cache: of these, from the cache. */
void docsearch_progress(DocSearch *d, int *read, int *unread, int *from_cache);

/* Cleans the reply of a helper in place (n bytes), and returns the new length: valid UTF-8, one space between words,
 * no empty lines, no control characters, and marks only in their exact form. */
size_t docsearch_clean(char *text, size_t n);

#endif
