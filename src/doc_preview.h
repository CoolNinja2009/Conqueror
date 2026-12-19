#pragma once
#include <stdint.h>
#include <wchar.h>

enum { DOC_EDGE = 1024, DOC_TEXT = 2048 };
typedef struct DocReply {
    uint32_t width, height, bytes; /* zero dimensions mean a UTF-8 excerpt */
} DocReply;

#ifdef CONQUEROR_DOC_PREVIEW
#include "bare.h"
typedef struct DocPreview {
    BareImage image;
    char text[DOC_TEXT];
} DocPreview;
const DocPreview *doc_preview(const wchar_t *path, uint64_t size, uint64_t modified);
void doc_preview_clear(void);
#endif
