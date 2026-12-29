/* On Windows fpdfview.h includes windows.h. Keep that dependency here. */
#include "../../plat_doc_pdf.h"
#include "../../../doc_preview.h"
#include "../../../doc_text.h"
#include <stdlib.h>
#include <fpdfview.h>
#include <fpdf_doc.h>
#include <fpdf_text.h>

static int pdf_read(void *ctx, unsigned long offset, unsigned char *dst, unsigned long n) {
    return plat_file_seek(ctx, offset, PLAT_SEEK_SET, NULL) && plat_file_read_all(ctx, dst, n);
}

static void meta(FPDF_DOCUMENT doc, const char *name, char *out, int cap) {
    static unsigned short b[1024];
    unsigned long bytes = FPDF_GetMetaText(doc, name, b, sizeof b);
    if (bytes > 2 && bytes <= sizeof b) doc_facts_utf16(b, (int)(bytes / 2), out, cap);
}

void plat_pdf_preview(PlatFile *file, uint64_t size, int number, PlatFile *out) {
    DocFacts facts = { 0 };
    if (size > UINT32_MAX) return;
    FPDF_InitLibrary();
    FPDF_FILEACCESS access = { (unsigned long)size, pdf_read, file };
    FPDF_DOCUMENT doc = FPDF_LoadCustomDocument(&access, NULL);
    FPDF_PAGE page = doc ? FPDF_LoadPage(doc, number) : NULL;
    if (doc) {
        int pages = FPDF_GetPageCount(doc);
        facts.pages = pages > 0 ? (uint32_t)pages : 0;
        meta(doc, "Title", facts.title, sizeof facts.title);
        meta(doc, "Author", facts.author, sizeof facts.author);
    } else facts.secret = FPDF_GetLastError() == FPDF_ERR_PASSWORD;
    if (page) {
        facts.width = (float)FPDF_GetPageWidth(page);
        facts.height = (float)FPDF_GetPageHeight(page);
    }
    if (!plat_file_write_all(out, &facts, sizeof facts)) return;
    if (page) {
        double w = FPDF_GetPageWidth(page), h = FPDF_GetPageHeight(page);
        if (w > 0 && h > 0 && w < 1000000 && h < 1000000) {
            double longest = w > h ? w : h;
            int x = (int)(DOC_EDGE * (w / longest) + 0.5);
            int y = (int)(DOC_EDGE * (h / longest) + 0.5);
            FPDF_BITMAP bitmap = FPDFBitmap_Create(x, y, 1);
            if (bitmap) {
                FPDFBitmap_FillRect(bitmap, 0, 0, x, y, 0xffffffff);
                FPDF_RenderPageBitmap(bitmap, page, 0, 0, x, y, 0, FPDF_REVERSE_BYTE_ORDER | FPDF_ANNOT);
                DocReply r = { x, y, x * y * 4 };
                if (plat_file_write_all(out, &r, sizeof r))
                    plat_file_write_all(out, FPDFBitmap_GetBuffer(bitmap), r.bytes);
                FPDFBitmap_Destroy(bitmap);
            }
        }
        FPDF_ClosePage(page);
    }
    if (doc) FPDF_CloseDocument(doc);
    FPDF_DestroyLibrary();
}

uint8_t *plat_pdf_picture(PlatFile *file, uint64_t size, int edge, int *w, int *h) {
    uint8_t *px = NULL;
    if (size > UINT32_MAX) return NULL;
    FPDF_InitLibrary();
    FPDF_FILEACCESS access = { (unsigned long)size, pdf_read, file };
    FPDF_DOCUMENT doc = FPDF_LoadCustomDocument(&access, NULL);
    FPDF_PAGE page = doc ? FPDF_LoadPage(doc, 0) : NULL;
    double pw = page ? FPDF_GetPageWidth(page) : 0, ph = page ? FPDF_GetPageHeight(page) : 0;
    if (pw > 0 && ph > 0 && pw < 1000000 && ph < 1000000) {
        double k = edge / (pw > ph ? pw : ph);
        *w = (int)(pw * k + 0.5), *h = (int)(ph * k + 0.5);
        if (*w < 1) *w = 1;
        if (*h < 1) *h = 1;
        px = malloc((size_t)*w * *h * 4);
        FPDF_BITMAP bitmap = px ? FPDFBitmap_CreateEx(*w, *h, FPDFBitmap_BGRA, px, *w * 4) : NULL;
        if (bitmap) {
            FPDFBitmap_FillRect(bitmap, 0, 0, *w, *h, 0xffffffff);
            FPDF_RenderPageBitmap(bitmap, page, 0, 0, *w, *h, 0, FPDF_REVERSE_BYTE_ORDER | FPDF_ANNOT);
            FPDFBitmap_Destroy(bitmap);
        } else { free(px); px = NULL; }
    }
    if (page) FPDF_ClosePage(page);
    if (doc) FPDF_CloseDocument(doc);
    FPDF_DestroyLibrary();
    return px;
}

/* The lines of the paper are joined, so a phrase that continues on the next line is found. A line of the text ends
 * after a sentence, or when it is long. */
static void page_text(FPDF_TEXTPAGE page, DocText *t) {
    enum { CHUNK = 16 * 1024, LONG_LINE = 1500 };
    static unsigned short b[CHUNK + 1];
    int n = FPDFText_CountChars(page);
    uint32_t high = 0, before = 0;
    bool joined = false;                   /* a word that a hyphen divides continues after the line end */
    for (int at = 0; at < n && doc_text_more(t); at += CHUNK) {
        int want = n - at < CHUNK ? n - at : CHUNK;
        int got = FPDFText_GetText(page, at, want, b) - 1;   /* the count includes the NUL */
        for (int i = 0; i < got; i++) {
            uint32_t c = b[i];
            if (c == '\r') continue;
            if (c == 0xFFFE || c == 2) { joined = true; continue; }
            if (c == '\n') {
                if (joined) continue;
                if (before == '.' || before == '!' || before == '?' || before == ':' || t->n - t->line > LONG_LINE) doc_text_break(t);
                else doc_text_rune(t, ' ');
                before = 0;
                continue;
            }
            joined = false;
            if (c >= 0xD800 && c < 0xDC00) { high = c; continue; }
            if (c >= 0xDC00 && c < 0xE000) {
                if (high) doc_text_rune(t, 0x10000 + ((high - 0xD800) << 10) + (c - 0xDC00));
                high = 0;
                continue;
            }
            doc_text_rune(t, c);
            if (c > ' ') before = c;
        }
    }
    doc_text_break(t);
}

void plat_pdf_text(PlatFile *file, uint64_t size, DocText *t) {
    static bool ready;
    if (size > UINT32_MAX) { t->status = DOC_TEXT_UNREAD; return; }
    if (!ready) FPDF_InitLibrary();        /* once: the process reads many documents */
    ready = true;
    FPDF_FILEACCESS access = { (unsigned long)size, pdf_read, file };
    FPDF_DOCUMENT doc = FPDF_LoadCustomDocument(&access, NULL);
    if (!doc) {
        t->status = FPDF_GetLastError() == FPDF_ERR_PASSWORD ? DOC_TEXT_PROTECTED : DOC_TEXT_DAMAGED;
        return;
    }
    int pages = FPDF_GetPageCount(doc);
    for (int i = 0; i < pages && doc_text_more(t); i++) {
        FPDF_PAGE page = FPDF_LoadPage(doc, i);
        FPDF_TEXTPAGE text = page ? FPDFText_LoadPage(page) : NULL;
        if (text) {
            doc_text_page(t, (unsigned)i + 1);
            page_text(text, t);
            FPDFText_ClosePage(text);
        }
        if (page) FPDF_ClosePage(page);
    }
    FPDF_CloseDocument(doc);
}
