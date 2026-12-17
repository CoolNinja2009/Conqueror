/* edfile.h: the editor's file model. It classifies the bytes of a file, loads files on a worker thread, saves
 * a document safely, and finds the indentation of a text (docs/plans/m10-code-editor.md, section 2.4).
 *
 * This module has no Bare and no Windows header. Paths are PlatChar paths, as the platform layer takes them.
 *
 * Save sequence (edfile_save_lines and edfile_save_bytes):
 *  1. Open the target and get its final path, so that a symbolic link stays a link.
 *  2. Stop when the target has the read-only attribute or more than one hard link.
 *  3. Stop with ED_SAVE_CHANGED when the size or the written time is not the same as in EdFileInfo.disk.
 *  4. Write a new file "<name>.~conq-<pid>-<n>.tmp" in the same folder (PLAT_CREATE_NEW), through a 64 KB buffer.
 *     Flush it, close it and check its size.
 *  5. Replace the target with plat_replace_file. The target keeps its ACL, attributes, creation time and streams.
 *  6. On a failure, delete the temporary file. The original file does not change. There is never a write into
 *     the original file. When a failed replace removed the original file, give the temporary file the original
 *     name. If that also fails, keep the temporary file and return ED_SAVE_KEPT. */
#ifndef CONQUEROR_EDFILE_H
#define CONQUEROR_EDFILE_H

#include "plat/plat.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Limits. The "Safe saving" task can change them. */
#define ED_TEXT_MAX   (16u * 1024u * 1024u)  /* the largest file that the editor opens as text */
#define ED_LINE_MAX   32768                  /* a longer line (bytes) gives the hex view */
#define ED_SYNTAX_MAX (2u * 1024u * 1024u)   /* no syntax colours for a larger document */
#define ED_DOCS_MAX   32                     /* open documents */

typedef enum EdEncoding { ED_ENC_UTF8, ED_ENC_UTF16LE, ED_ENC_UTF16BE, ED_ENC_UNKNOWN } EdEncoding;
typedef enum EdEol { ED_EOL_NONE, ED_EOL_LF, ED_EOL_CRLF, ED_EOL_CR, ED_EOL_MIXED } EdEol;
typedef enum EdKind { ED_KIND_TEXT, ED_KIND_HEX, ED_KIND_TOO_LARGE, ED_KIND_ONLINE_ONLY, ED_KIND_ERROR } EdKind;
/* Why a document is read-only (bits of EdFileInfo.read_only). */
enum { ED_RO_ENCODING = 1, ED_RO_EOL = 2, ED_RO_ATTR = 4, ED_RO_LINKS = 8, ED_RO_COPY = 16 };

/* What the disk had when the file was read or saved. */
typedef struct EdFileInfo {
    PlatFileInfo disk;                 /* identity, size, times, attributes, hard link count */
    uint64_t hash;                     /* FNV-1a 64 of all bytes */
    EdEncoding encoding;
    bool bom;
    EdEol eol;
    bool final_newline;
    int longest_line;                  /* UTF-8 bytes, without the line ending, as Bare splits the text (at LF only;
                                        * a lone CR stays inside the line) */
    uint32_t read_only;                /* ED_RO_* bits; 0: the document can be saved */
    EdKind kind;
} EdFileInfo;

/* Lines of a text, without their line endings. The editor core reads a document through this, so it does not
 * need Bare. */
typedef struct EdText {
    void *user;
    int (*count)(void *user);
    const char *(*line)(void *user, int line, int *len);
} EdText;

/* FNV-1a 64. Start with ED_HASH_START. */
#define ED_HASH_START 0xcbf29ce484222325ull
uint64_t ed_hash(uint64_t h, const void *data, size_t n);

/* True when the attributes mark a file that is not on the disk (a read downloads it). */
bool ed_online_only(uint32_t attrs);

/* Classifies the bytes of a file (a pure function). Fill info->disk first: its attributes, hard link count and
 * size take part. This sets all other fields. When info->disk says "online-only" or "too large", bytes can be
 * NULL. A UTF-16 file needs a BOM to be text. */
void edfile_classify(const uint8_t *bytes, size_t n, EdFileInfo *info);

/* ---- loader ---------------------------------------------------------------------------------------------------- */

/* One worker thread reads files for the UI. The UI asks with a path and gets a ticket. The worker reads the file
 * in 1 MB parts, classifies it and calls the wake function. The UI takes the result with the ticket. A ticket that
 * the UI cancelled gives no result. The worker keeps no handle open after a read. */
typedef struct EdLoader EdLoader;
enum { ED_LOAD_COPY = 1 };            /* the file is a copy from an archive: ED_RO_COPY */

typedef struct EdLoad {
    uint64_t ticket;
    PlatChar *path;                    /* the path that the UI gave */
    EdFileInfo info;
    PlatErr err;                       /* kind ED_KIND_ERROR: why the read failed */
    char *text;                        /* ED_KIND_TEXT: UTF-8 text without a BOM (UTF-16 is converted) */
    size_t len;
} EdLoad;

EdLoader *edload_start(void (*wake)(void *user), void *user);
/* Stops the worker (it cancels the work and joins the thread) and frees all results. */
void      edload_stop(EdLoader *l);
/* Returns the ticket (never 0), or 0 when there is no memory. */
uint64_t  edload_request(EdLoader *l, const PlatChar *path, uint32_t flags);
/* The result of the ticket is dropped. A read of that file stops (plat_file_cancel_io). */
void      edload_cancel(EdLoader *l, uint64_t ticket);
/* The result when it is ready, else NULL. The caller owns it: free it with edload_free. */
EdLoad   *edload_take(EdLoader *l, uint64_t ticket);
/* Waits up to ms until the ticket is no longer in the queue or in the work (for tests). True when it is not. */
bool      edload_wait(EdLoader *l, uint64_t ticket, uint32_t ms);
void      edload_free(EdLoad *r);

/* Reads and classifies one file on the calling thread, as the worker does. cancel can be NULL. */
EdLoad   *edload_read(const PlatChar *path, uint32_t flags, PlatAtomic *cancel);

/* ---- save ------------------------------------------------------------------------------------------------------ */

typedef enum EdSave {
    ED_SAVE_OK,
    ED_SAVE_READ_ONLY,                 /* the document or the file is read-only (attribute, hard links) */
    ED_SAVE_CHANGED,                   /* the file changed on disk after the read */
    ED_SAVE_TOO_LARGE,                 /* more than ED_TEXT_MAX bytes */
    ED_SAVE_FAILED,                    /* see the PlatErr */
    ED_SAVE_KEPT,                      /* the replace failed and the file is gone from the disk: the text stays in
                                        * the temporary file "<name>.~conq-<numbers>.tmp" in the same folder */
} EdSave;

/* Saves the lines of t to path, with the BOM of info->bom and the line ending of info->eol (CRLF gives "\r\n",
 * all others "\n"). A line ending goes between two lines, not after the last line. force: save also when the file
 * changed on disk. On success, info gets the new disk data and hash. err gets the system error, or
 * PLAT_ERR_SUCCESS. */
EdSave edfile_save_lines(const PlatChar *path, EdFileInfo *info, const EdText *t, bool force, PlatErr *err);
/* The same with the bytes of the file as they are (no BOM is added). */
EdSave edfile_save_bytes(const PlatChar *path, EdFileInfo *info, const void *bytes, size_t n, bool force,
                         PlatErr *err);

/* ---- indentation ----------------------------------------------------------------------------------------------- */

typedef struct EdIndent {
    bool tabs;                         /* the text uses tabs */
    int width;                         /* 2, 3, 4 or 8 */
} EdIndent;
/* Reads the first 2,000 lines. Without a clear result: 4 spaces. */
EdIndent ed_detect_indent(const EdText *t);

#endif
