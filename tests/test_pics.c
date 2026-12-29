/* test_pics.c: which files have a picture (src/pics.c). The readers run in ConquerorDoc: tools/test_pictures.py. */
#include "pics.h"
#include "quick.h"
#include "test.h"

#include <string.h>

int main(void) {
    char ext[16];
    CHECK(pics_class("jpg") == PIC_PLAIN && pics_class("JPG") == PIC_PLAIN);
    CHECK(pics_class("CR3") == PIC_RAW && pics_class("nef") == PIC_RAW && pics_class("dng") == PIC_RAW);
    CHECK(pics_class("psd") == PIC_MADE && pics_class("glb") == PIC_MADE && pics_class("jxl") == PIC_MADE);
    CHECK(pics_class("pdf") == PIC_DOC);
    CHECK(pics_class("txt") == PIC_NONE && pics_class("") == PIC_NONE && pics_class(NULL) == PIC_NONE);
    CHECK(pics_class("ps") == PIC_NONE && pics_class("d p") == PIC_NONE && pics_class("averylongextension") == PIC_NONE);
    CHECK(pics_by_ffmpeg("exr") && !pics_by_ffmpeg("psd"));
    CHECK(pics_can_be_text("svg") && !pics_can_be_text("psd"));
    pics_ext(L"C:\\a.b\\Photo.CR2", ext, sizeof ext);
    CHECK(!strcmp(ext, "cr2"));
    pics_ext(L"C:\\a.b\\Photo", ext, sizeof ext);
    CHECK(!ext[0]);
    pics_ext(L"C:\\a.b\\.jpg", ext, sizeof ext);
    CHECK(!ext[0]);
    int w = 0, h = 0;
    const uint8_t psd[26] = { '8', 'B', 'P', 'S', 0, 1, 0, 0, 0, 0, 0, 0, 0, 3, 0, 0, 1, 0xF4, 0, 0, 2, 0xBC };
    CHECK(pics_header_size(psd, 26, &w, &h) && w == 700 && h == 500);
    CHECK(!pics_header_size(psd, 20, &w, &h) && !pics_header_size((const uint8_t *)"plain text of a file.....", 25, &w, &h));
    pics_ext(L"a.\x00E9t\x00E9", ext, sizeof ext);
    CHECK(!ext[0]);
    CHECK(pics_class_of(L"/home/a/model.STL") == PIC_MADE);
    CHECK(quick_kind(L"a.cr2", false) == QK_IMAGE && quick_kind(L"a.psd", false) == QK_IMAGE);
    CHECK(quick_kind(L"a.epub", false) == QK_IMAGE && quick_kind(L"a.cbz", false) == QK_IMAGE);
    CHECK(quick_kind(L"a.apk", false) == QK_ARCHIVE || quick_kind(L"a.apk", false) == QK_IMAGE);
    CHECK(quick_kind(L"a.zip", false) == QK_ARCHIVE && quick_kind(L"a.pdf", false) == QK_PDF && quick_kind(L"a.ttf", false) == QK_FONT);
    CHECK(!quick_is_image(L"a.cr2") && !quick_is_image(L"a.psd"));   /* the convert writes only what the system reads */
    return TEST_EXIT();
}
