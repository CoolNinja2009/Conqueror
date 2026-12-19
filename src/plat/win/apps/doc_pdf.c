/* On Windows fpdfview.h includes windows.h. Keep that dependency here. */
#include "../../plat_doc_pdf.h"
#include "../../../doc_preview.h"
#include <fpdfview.h>

static int pdf_read(void *ctx, unsigned long offset, unsigned char *dst, unsigned long n) {
    return plat_file_seek(ctx, offset, PLAT_SEEK_SET, NULL) && plat_file_read_all(ctx, dst, n);
}

void plat_pdf_preview(PlatFile *file, uint64_t size, PlatFile *out) {
    if (size > UINT32_MAX) return;
    FPDF_InitLibrary();
    FPDF_FILEACCESS access = { (unsigned long)size, pdf_read, file };
    FPDF_DOCUMENT doc = FPDF_LoadCustomDocument(&access, NULL);
    FPDF_PAGE page = doc ? FPDF_LoadPage(doc, 0) : NULL;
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
