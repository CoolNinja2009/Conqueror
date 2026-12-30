/* The preview: a single document per process. Only facts, pixels or plain text go back to the pane.
 * The third argument is the page of a PDF, from 0.
 * "picture <file> <new file>" makes a picture file (doc_pic.c). The text mode for the content search (a third argument "text") is in doc_text.c. */
#include "doc_pic.h"
#include "doc_preview.h"
#include "doc_text.h"
#include "plat/plat.h"
#include "plat/plat_worker.h"
#include <stdlib.h>
#include <string.h>
#include "plat/plat_doc_pdf.h"
#include "miniz.h"
#define STB_IMAGE_IMPLEMENTATION
#define STBI_NO_STDIO
#define STBI_ONLY_JPEG
#define STBI_ONLY_PNG
#define STBI_MAX_DIMENSIONS DOC_EDGE
#include "stb_image.h"

static bool read_at(PlatFile *file, uint64_t offset, void *dst, size_t n) {
    return plat_file_seek(file, offset, PLAT_SEEK_SET, NULL) && plat_file_read_all(file, dst, n);
}

static size_t zip_read(void *ctx, mz_uint64 offset, void *dst, size_t n) {
    return read_at(ctx, offset, dst, n) ? n : 0;
}

/* Read just the visible text runs. Never resolve links, declarations or external entities. */
static void excerpt(const char *xml, bool odf, PlatFile *out) {
    char text[DOC_TEXT];
    unsigned n = 0;
    bool visible = false, space = false;
    while (*xml && n < DOC_TEXT - 2) {
        if (*xml == '<') {
            const char *end = strchr(xml, '>');
            if (!end) break;
            bool close = xml[1] == '/';
            const char *tag = xml + (close ? 2 : 1);
            size_t len = strcspn(tag, " />\t\r\n");
            if (odf) {
                if (len == 6 && (!memcmp(tag, "text:p", 6) || !memcmp(tag, "text:h", 6)))
                    visible = !close;
                if ((len == 6 && !memcmp(tag, "text:s", 6)) || (len == 8 && !memcmp(tag, "text:tab", 8))) space = true;
            } else {
                visible = !close && ((len == 3 && (!memcmp(tag, "w:t", 3) || !memcmp(tag, "a:t", 3))) ||
                                     (len == 1 && (*tag == 't' || *tag == 'v')));
                if (len == 5 && !memcmp(tag, "w:tab", 5)) space = true;
            }
            if (close && ((len >= 2 && tag[len-2] == ':' && (tag[len-1] == 'p' || tag[len-1] == 'h')) ||
                          (len == 2 && !memcmp(tag, "si", 2)) || (len == 1 && *tag == 'c'))) space = true;
            xml = end + 1;
            continue;
        }
        unsigned char c = (unsigned char)*xml++;
        if (!visible) continue;
        if (c <= ' ') { space = true; continue; }
        if (space && n) text[n++] = ' ';
        space = false;
        if (c == '&') {
            static const char *names[] = { "amp;", "lt;", "gt;", "quot;", "apos;" };
            for (int i = 0; i < 5; i++) {
                size_t len = strlen(names[i]);
                if (!strncmp(xml, names[i], len)) { c = "&<>\"'"[i]; xml += len; break; }
            }
        }
        text[n++] = (char)c;
    }
    if (!n) return;
    while (n && (*xml & 0xc0) == 0x80) { --n; --xml; }
    DocReply r = { 0, 0, n };
    if (n && plat_file_write_all(out, &r, sizeof r)) plat_file_write_all(out, text, n);
}

/* PowerPoint and Impress can save a cover image, including the slide background and artwork. */
static bool cover(mz_zip_archive *zip, PlatFile *out) {
    const char *names[] = { "docProps/thumbnail.jpeg", "docProps/thumbnail.jpg", "docProps/thumbnail.png",
                            "Thumbnails/thumbnail.png" };
    for (int i = 0; i < 4; i++) {
        int index = mz_zip_reader_locate_file(zip, names[i], NULL, 0);
        mz_zip_archive_file_stat entry;
        if (index < 0 || !mz_zip_reader_file_stat(zip, index, &entry) || entry.m_is_encrypted ||
            !entry.m_uncomp_size || entry.m_uncomp_size > 4 * 1024 * 1024) continue;
        size_t len;
        void *bytes = mz_zip_reader_extract_to_heap(zip, index, &len, 0);
        if (!bytes) continue;
        int w, h;
        unsigned char *rgba = stbi_load_from_memory(bytes, (int)len, &w, &h, NULL, 4);
        mz_free(bytes);
        if (!rgba) continue;
        DocReply r = { w, h, w * h * 4 };
        if (plat_file_write_all(out, &r, sizeof r)) plat_file_write_all(out, rgba, r.bytes);
        stbi_image_free(rgba);
        return true;
    }
    return false;
}

static void office_preview(PlatFile *file, uint64_t size, PlatFile *out, bool presentation) {
    mz_zip_archive zip = {0};
    zip.m_pRead = zip_read;
    zip.m_pIO_opaque = file;
    if (!mz_zip_reader_init(&zip, size, MZ_ZIP_FLAG_DO_NOT_SORT_CENTRAL_DIRECTORY)) return;
    if (presentation && cover(&zip, out)) {
        mz_zip_reader_end(&zip);
        return;
    }
    /* Word on the web saves the text of some documents as word/document2.xml. */
    char body[32] = "word/document.xml";
    mz_uint n = mz_zip_reader_locate_file(&zip, body, NULL, 0) < 0 ? mz_zip_reader_get_num_files(&zip) : 0;
    for (mz_uint i = 0; i < n; i++) {
        char name[64];
        mz_zip_reader_get_filename(&zip, i, name, sizeof name);
        if (!strncmp(name, "word/document", 13) && strspn(name + 13, "0123456789") == strlen(name) - 17 && strlen(name) < sizeof body &&
            !strcmp(name + strlen(name) - 4, ".xml")) { strcpy(body, name); break; }
    }
    const char *parts[] = { body, "ppt/slides/slide1.xml", "xl/sharedStrings.xml",
                            "xl/worksheets/sheet1.xml", "content.xml" };
    for (int i = 0; i < 5; ++i) {
        int index = mz_zip_reader_locate_file(&zip, parts[i], NULL, 0);
        mz_zip_archive_file_stat entry;
        if (index < 0 || !mz_zip_reader_file_stat(&zip, index, &entry)) continue;
        if (entry.m_uncomp_size > 16 * 1024 * 1024 || entry.m_is_encrypted) break;
        size_t len = (size_t)entry.m_uncomp_size;
        char *xml = malloc(len + 1);
        if (xml && mz_zip_reader_extract_to_mem(&zip, index, xml, len, 0)) {
            xml[len] = 0;
            excerpt(xml, !strcmp(parts[i], "content.xml"), out);
        }
        free(xml);
        break;
    }
    mz_zip_reader_end(&zip);
}

int main(void) {
    int argc;
    wchar_t **args = plat_args(&argc);
    bool text = args && argc == 4 && !wcscmp(args[3], L"text");
    if (!args || argc != 4) return 1;
    if (!wcscmp(args[1], L"picture")) return doc_pic(args[2], args[3]);
    int page = (int)wcstol(args[3], NULL, 10);
    PlatFile *in = plat_worker_pipe_open(wcstoull(args[1], NULL, 10));
    PlatFile *out = plat_worker_pipe_open(wcstoull(args[2], NULL, 10));
    plat_args_free(args);
    if (text) {
        if (in && out) doc_text_serve(in, out);
        return 0;
    }
    wchar_t path[32768];
    uint32_t len;
    if (!in || !out || !plat_file_read_all(in, &len, sizeof len) || !len || len >= 32768 ||
        !plat_file_read_all(in, path, len * sizeof(wchar_t))) return 1;
    path[len] = 0;
    PlatStat st;
    if (!plat_stat(path, &st) || (st.attrs & (PLAT_ATTR_DIRECTORY | PLAT_ATTR_OFFLINE |
        PLAT_ATTR_RECALL_ON_OPEN | PLAT_ATTR_RECALL_ON_DATA_ACCESS))) return 1;
    PlatFile *file = plat_file_open(path, PLAT_OPEN_READ | PLAT_SHARE_ALL);
    if (!file) return 1;
    const wchar_t *ext = wcsrchr(path, '.');
    if (ext && !_wcsicmp(ext, L".pdf")) plat_pdf_preview(file, st.size, page, out);
    else if (ext) {
        DocFacts facts = { 0 };
        doc_facts_package(file, st.size, ext, &facts);
        if (plat_file_write_all(out, &facts, sizeof facts) && !facts.secret)
            office_preview(file, st.size, out, !_wcsnicmp(ext, L".pp", 3) || !_wcsicmp(ext, L".odp"));
    }
    plat_file_close(file);
    plat_file_close(out);
    plat_file_close(in);
    return 0;
}
