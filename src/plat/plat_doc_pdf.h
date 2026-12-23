#pragma once
#include "plat_file.h"

/* Write the first page as a DocReply followed by RGBA pixels. Worker only. */
void plat_pdf_preview(PlatFile *file, uint64_t size, PlatFile *out);

/* The text of each page (doc_text.h). Worker only. */
struct DocText;
void plat_pdf_text(PlatFile *file, uint64_t size, struct DocText *text);
