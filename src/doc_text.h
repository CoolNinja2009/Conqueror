/* doc_text.h: the text of one document, for the content search (docs/plans/m23-document-search.md).
 *
 * ConquerorDoc.exe <in> <out> text   answers one request after another until its pipe closes:
 *   request  DocTextAsk, then ask.len wide characters (the path in its API form)
 *   reply    DocTextReply, then reply.bytes bytes of text
 * The text is UTF-8 lines. A line that starts with DOC_MARK is not text: "P12" is a page, "S3" a slide and
 * "TBudget" a sheet. The host does not trust the reply: it checks each length and cleans each line
 * (docsearch.c). */
#ifndef CONQUEROR_DOC_TEXT_H
#define CONQUEROR_DOC_TEXT_H

#include <stdbool.h>
#include <stdint.h>
#include <wchar.h>

#define DOC_MARK '\x01'
#define DOC_MARK_PAGE 'P'
#define DOC_MARK_SLIDE 'S'
#define DOC_MARK_SHEET 'T'

#define DOC_TEXT_BYTES (8u << 20)          /* the text of one document */
#define DOC_TEXT_UNPACKED (256ull << 20)   /* the XML that one document can unpack to */
#define DOC_TEXT_MEMORY (512ull << 20)     /* the memory of the helper */
#define DOC_TEXT_SOFT_MS 8000              /* the helper stops and sends the text up to there */

/* The numbers go into the cache file: add new ones at the end. */
typedef enum DocTextStatus {
    DOC_TEXT_OK = 0,
    DOC_TEXT_PARTIAL,       /* a limit of size, or a damaged part: the text up to there */
    DOC_TEXT_SLOW,          /* the limit of time: the text up to there, perhaps none */
    DOC_TEXT_DAMAGED,
    DOC_TEXT_PROTECTED,     /* needs a password */
    DOC_TEXT_UNREAD,        /* could not be opened, or is only online */
    DOC_TEXT_STOPPED,       /* from the host only: the helper ended, or did not answer in time */
} DocTextStatus;

enum { DOC_ASK_ONLINE = 1 };               /* read a file that is only online too, which downloads it */
typedef struct DocTextAsk { uint32_t len, flags; } DocTextAsk;
typedef struct DocTextReply { uint32_t status, bytes; } DocTextReply;

/* ---- in the helper only ---- */

struct PlatFile;
typedef struct DocText {
    char *p;                /* DOC_TEXT_BYTES */
    uint32_t n, line;       /* the length, and the start of the last line */
    uint64_t deadline;      /* plat_ticks_ms */
    DocTextStatus status;
} DocText;

bool doc_text_more(DocText *t);            /* false: a limit is reached, and the status tells which */
void doc_text_rune(DocText *t, uint32_t c);
void doc_text_break(DocText *t);           /* the end of a line */
void doc_text_page(DocText *t, unsigned page);

/* The facts of an Office or OpenDocument file (doc_preview.h): pages, slides, sheets, words, title and author. */
struct DocFacts;
void doc_facts_package(struct PlatFile *file, uint64_t size, const wchar_t *ext, struct DocFacts *out);
void doc_facts_utf16(const unsigned short *s, int n, char *out, int cap);

/* Answers requests until the host closes the pipe. */
void doc_text_serve(struct PlatFile *in, struct PlatFile *out);

#endif
