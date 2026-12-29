/* edfile.h: the editor's file model. It classifies the bytes of a file, decodes and encodes the text, loads files
 * on a worker thread, saves a document safely, and finds the indentation of a text
 * (docs/plans/m10-code-editor.md, section 2.4, and docs/plans/m10-safe-saving.md, sections 2.1 to 2.5).
 *
 * This module has no Bare and no Windows header. Paths are PlatChar paths, as the platform layer takes them.
 *
 * Text: the loader decodes the file (UTF-8, UTF-16 LE or BE with or without a BOM, or the system ANSI code page)
 * and splits it at LF, CRLF and a lone CR. The editor gets the lines joined by "\n" only: it never sees a CR byte
 * from the file. The loader proves for each line that the encoder gives back the same bytes (edtext.c). When the
 * proof fails, the document is read-only (ED_RO_ENCODING). The save uses the same line encoder.
 *
 * Line endings: a file with one style keeps that style. A file with mixed endings gets an EdEolMap. The save
 * matches the present lines to the map with a line diff (eddiff.h) and gives each line its old ending. The map only
 * selects line endings: a wrong entry can change a line ending, but it cannot lose or change text.
 *
 * Save sequence (edfile_save_text and edfile_save_bytes):
 *  1. Make all bytes of the new file in memory. A character that the encoding cannot store stops the save
 *     (ED_SAVE_ENCODING) before a file is touched.
 *  2. Open the target and get its final path, so that a symbolic link stays a link.
 *  3. Stop when the target has the read-only attribute or more than one hard link.
 *  4. Stop with ED_SAVE_CHANGED when the identity (volume and file id), the size or the written time is not the same
 *     as in EdFileInfo.disk. Stop with ED_SAVE_GONE when the file is no longer on the disk. force continues.
 *  5. Write a new file "<name>.~conq-<pid>-<n>.tmp" in the same folder (PLAT_CREATE_NEW), with a long <name> cut
 *     to the limit of the file system. Flush it, close it and check its size.
 *  6. Replace the target with plat_replace_file. The target keeps its ACL, attributes, creation time and streams.
 *  7. On a failure, delete the temporary file. The original file does not change. There is never a write into
 *     the original file. When a failed replace removed the original file, give the temporary file the original
 *     name. If that also fails, keep the temporary file and return ED_SAVE_KEPT. A temporary file that a crash left
 *     stays on the disk: it can hold the only copy of the user's text. */
#ifndef CONQUEROR_EDFILE_H
#define CONQUEROR_EDFILE_H

#include "plat/plat.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Limits. */
#define ED_TEXT_MAX   (16u * 1024u * 1024u)  /* the largest file that the editor opens as text */
#define ED_LINE_MAX   32768                  /* a longer line (UTF-8 bytes) gives ED_KIND_LARGE_LINE */
#define ED_SYNTAX_MAX (2u * 1024u * 1024u)   /* no syntax colours for a larger document */
#define ED_DOCS_MAX   32                     /* open documents */

/* ED_ENC_UNKNOWN: bytes that are not valid UTF-8 when the system code page is UTF-8 (read-only, shown as UTF-8). */
typedef enum EdEncoding { ED_ENC_UTF8, ED_ENC_UTF16LE, ED_ENC_UTF16BE, ED_ENC_UNKNOWN, ED_ENC_ANSI } EdEncoding;
typedef enum EdEol { ED_EOL_NONE, ED_EOL_LF, ED_EOL_CRLF, ED_EOL_CR, ED_EOL_MIXED } EdEol;
/* ED_KIND_LARGE_LINE: a line longer than ED_LINE_MAX. */
typedef enum EdKind {
    ED_KIND_TEXT, ED_KIND_HEX, ED_KIND_TOO_LARGE, ED_KIND_ONLINE_ONLY, ED_KIND_ERROR, ED_KIND_LARGE_LINE
} EdKind;
/* Why a document is read-only (bits of EdFileInfo.read_only). Nothing sets ED_RO_EOL now: all line endings can be
 * saved. */
enum { ED_RO_ENCODING = 1, ED_RO_EOL = 2, ED_RO_ATTR = 4, ED_RO_LINKS = 8, ED_RO_COPY = 16 };

/* What the disk had when the file was read or saved. */
typedef struct EdFileInfo {
    PlatFileInfo disk;                 /* identity, size, times, attributes, hard link count */
    uint64_t hash;                     /* FNV-1a 64 of all bytes */
    EdEncoding encoding;
    uint32_t code_page;                /* ED_ENC_ANSI: the code page of the bytes; else 0 */
    bool bom;
    EdEol eol;                         /* the style of the file; ED_EOL_MIXED: see EdEolMap */
    EdEol new_eol;                     /* the ending for new lines: the most frequent style; CRLF when none */
    bool final_newline;
    int longest_line;                  /* UTF-8 bytes, without the line ending, as the editor splits the text */
    uint32_t read_only;                /* ED_RO_* bits; 0: the document can be saved */
    EdKind kind;
} EdFileInfo;

/* The line endings of a file with mixed line endings. */
typedef struct EdEolMap {
    int count;                         /* lines, as the editor splits them */
    uint8_t *eol;                      /* the ending after each line: ED_EOL_LF, CRLF or CR; ED_EOL_NONE for the last */
    uint64_t *hash;                    /* ed_hash of the UTF-8 text of each line */
} EdEolMap;
void ed_eolmap_free(EdEolMap *m);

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
 * NULL. code_page is the system ANSI code page (plat_ansi_code_page). The order of the checks: a BOM, valid UTF-8,
 * UTF-16 without a BOM (many zero bytes at the odd or the even places), then ANSI. U+0000 gives ED_KIND_HEX. */
void edfile_classify(const uint8_t *bytes, size_t n, uint32_t code_page, EdFileInfo *info);
/* The same with a forced encoding. ED_ENC_UNKNOWN: find the encoding as edfile_classify does. A BOM of the forced
 * encoding at the start is skipped and sets info->bom. */
void edfile_classify_as(const uint8_t *bytes, size_t n, uint32_t code_page, EdEncoding enc, EdFileInfo *info);

/* The first bytes of a file that a sniff reads (ED_LOAD_SNIFF). */
#define ED_SNIFF_BYTES (16u * 1024u)
/* Classifies a sample of the first n bytes of a file of file_size bytes (a pure function). Fill info->disk first, as
 * for edfile_classify. The sample size, not the file size, goes into the classify, so a large file does not give
 * ED_KIND_TOO_LARGE. When the sample is shorter than the file and the result is ED_ENC_ANSI or ED_ENC_UNKNOWN, the
 * sample can end in the middle of a UTF-8 character: the classify is done again without that character, and a
 * UTF-8 result is kept. A line of the sample that is longer than ED_LINE_MAX gives ED_KIND_TEXT, because a sample
 * cannot show the length of the lines of the file. Thus the kind is ED_KIND_TEXT, ED_KIND_HEX or
 * ED_KIND_ONLINE_ONLY. At the end, info->disk.size is file_size. info->hash is the hash of the sample only. The rule
 * is the rule of the Editor tab: the sniff adds no rule of its own. */
void edfile_sniff(const uint8_t *b, size_t n, uint64_t file_size, uint32_t code_page, EdFileInfo *info);

/* ---- text codec (edtext.c) ------------------------------------------------------------------------------------- */

/* Decodes and encodes one line at a time. The loader and the save use the same functions. */
typedef struct EdCodec {
    EdEncoding enc;                    /* ED_ENC_UNKNOWN works as UTF-8 */
    uint32_t code_page;                /* ED_ENC_ANSI */
    char *text;                        /* the result of ed_decode_line (UTF-8) */
    uint8_t *bytes;                    /* the result of ed_encode_line */
    wchar_t *w;                        /* work memory */
    int text_cap, bytes_cap, w_cap;
} EdCodec;
void ed_codec_init(EdCodec *c, EdEncoding enc, uint32_t code_page);
void ed_codec_free(EdCodec *c);
/* Decodes n bytes of one line (without its ending) to UTF-8 in c->text. Returns the length, -1 when there is no
 * memory. *exact is true when the decode is lossless: the bytes are valid in the encoding, and ed_encode_line gives
 * back the same bytes. When it is false, c->text is a form for display (U+FFFD for bad bytes). */
int ed_decode_line(EdCodec *c, const uint8_t *s, int n, bool *exact);
/* Encodes n bytes of UTF-8 text in c->bytes. Returns the length, -1 when there is no memory, -2 when the text has a
 * character that the encoding cannot store (or bytes that are not UTF-8): *bad_col (can be NULL) gets the byte
 * column of the first one. UTF-8 copies the bytes as they are. */
int ed_encode_line(EdCodec *c, const char *s, int n, int *bad_col);
/* The bytes of a line ending in an encoding (UTF-16: two bytes for each character). Returns the length (0 to 4). */
int ed_encode_eol(EdEncoding enc, EdEol eol, uint8_t out[4]);
/* The BOM of an encoding (UTF-8, UTF-16 LE, UTF-16 BE; none for the others). Returns the length (0 to 3). */
int ed_bom(EdEncoding enc, uint8_t out[3]);

/* Splits the bytes of a text (after the BOM) at LF, CRLF and a lone CR, in the code units of the encoding (two
 * bytes for UTF-16; an odd last byte stays in the last line). A text has one line more than line endings: "a\n"
 * gives "a" (LF) and "" (ED_EOL_NONE). */
typedef struct EdSplit {
    const uint8_t *b;
    size_t n, pos;
    int unit;                          /* 1 or 2 */
    bool le, done;
} EdSplit;
void ed_split_init(EdSplit *s, const uint8_t *b, size_t n, EdEncoding enc);
/* The next line is b[*start .. *start + *len), with the ending after it. False after the last line. */
bool ed_split_next(EdSplit *s, size_t *start, size_t *len, EdEol *eol);

/* ---- loader ---------------------------------------------------------------------------------------------------- */

/* One worker thread reads files for the UI. The UI asks with a path and gets a ticket. The worker reads the file
 * in 1 MB parts, classifies it and calls the wake function. The UI takes the result with the ticket. A ticket that
 * the UI cancelled gives no result. The worker keeps no handle open after a read. */
typedef struct EdLoader EdLoader;
/* Load flags.
 *  ED_LOAD_COPY   the file is a copy from an archive: ED_RO_COPY.
 *  ED_LOAD_SNIFF  read at most ED_SNIFF_BYTES (also of a file larger than ED_TEXT_MAX) and classify them with
 *                 edfile_sniff. The result has text NULL, map NULL, and info.disk from the open file (the full size).
 *                 info.kind is ED_KIND_TEXT, ED_KIND_HEX, ED_KIND_ONLINE_ONLY or ED_KIND_ERROR, never
 *                 ED_KIND_TOO_LARGE or ED_KIND_LARGE_LINE. A sniff never opens an online-only file, so it never
 *                 starts a download. The sniff finds the encoding itself: it ignores a forced encoding.
 *  ED_LOAD_FIRST  edload_request puts the request at the head of the queue, not at the tail. */
enum { ED_LOAD_COPY = 1, ED_LOAD_SNIFF = 2, ED_LOAD_FIRST = 4 };

typedef struct EdLoad {
    uint64_t ticket;
    PlatChar *path;                    /* the path that the UI gave */
    EdFileInfo info;
    PlatErr err;                       /* kind ED_KIND_ERROR: why the read failed */
    char *text;                        /* ED_KIND_TEXT: the UTF-8 lines joined by "\n" (no BOM, no CR from the file) */
    size_t len;
    EdEolMap *map;                     /* ED_EOL_MIXED: the line endings (owned; edload_free frees it), else NULL */
} EdLoad;

EdLoader *edload_start(void (*wake)(void *user), void *user);
/* Stops the worker (it cancels the work and joins the thread) and frees all results. */
void      edload_stop(EdLoader *l);
/* Returns the ticket (never 0), or 0 when there is no memory. */
uint64_t  edload_request(EdLoader *l, const PlatChar *path, uint32_t flags);
/* The same with a forced encoding (edfile_classify_as). A decode that is not lossless gives ED_RO_ENCODING. */
uint64_t  edload_request_as(EdLoader *l, const PlatChar *path, uint32_t flags, EdEncoding enc);
/* The result of the ticket is dropped. A read of that file stops (plat_file_cancel_io). */
void      edload_cancel(EdLoader *l, uint64_t ticket);
/* The result when it is ready, else NULL. The caller owns it: free it with edload_free. */
EdLoad   *edload_take(EdLoader *l, uint64_t ticket);
/* Waits up to ms until the ticket is no longer in the queue or in the work (for tests). True when it is not. */
bool      edload_wait(EdLoader *l, uint64_t ticket, uint32_t ms);
void      edload_free(EdLoad *r);

/* Reads and classifies one file on the calling thread, as the worker does. cancel can be NULL. */
EdLoad   *edload_read(const PlatChar *path, uint32_t flags, PlatAtomic *cancel);
EdLoad   *edload_read_as(const PlatChar *path, uint32_t flags, EdEncoding enc, PlatAtomic *cancel);

/* ---- save ------------------------------------------------------------------------------------------------------ */

typedef enum EdSave {
    ED_SAVE_OK,
    ED_SAVE_READ_ONLY,                 /* the document or the file is read-only (attribute, hard links) */
    ED_SAVE_CHANGED,                   /* the file changed on disk after the read */
    ED_SAVE_TOO_LARGE,                 /* more than ED_TEXT_MAX bytes */
    ED_SAVE_FAILED,                    /* see the PlatErr */
    ED_SAVE_KEPT,                      /* the replace failed and the file is gone from the disk: the text stays in
                                        * the temporary file "<name>.~conq-<numbers>.tmp" in the same folder */
    ED_SAVE_GONE,                      /* the file is no longer on the disk (err: PLAT_ERR_FILE_NOT_FOUND) */
    ED_SAVE_ENCODING,                  /* the encoding cannot store a character: see bad_line and bad_col */
} EdSave;

typedef struct EdSaveArgs {
    const EdText *text;
    EdEolMap **map;                    /* in: the map of the last read or save (NULL: one style); out: the new map */
    bool force;                        /* also when the file changed on disk, or is gone (the user said yes) */
    PlatErr err;                       /* out: the system error, or PLAT_ERR_SUCCESS */
    int bad_line, bad_col;             /* out, ED_SAVE_ENCODING: the first character that the encoding cannot store
                                        * (the line and the UTF-8 byte column, both from 0); else -1 */
} EdSaveArgs;

/* Saves the lines of a->text to path in the encoding of info, with the BOM of info->bom. Line endings: with a map
 * and info->eol ED_EOL_MIXED, each line keeps its old ending (the rules of docs/plans/m10-safe-saving.md, section
 * 2.3); else each line gets info->eol (info->new_eol when info->eol is NONE or MIXED). There is no ending after the
 * last line. On success, info gets the new disk data, hash and line endings, and *a->map the new map (or NULL when
 * the file has one style now). On a failure nothing changes. */
EdSave edfile_save_text(const PlatChar *path, EdFileInfo *info, EdSaveArgs *a);
/* Saves the bytes of the file as they are (no BOM is added). */
EdSave edfile_save_bytes(const PlatChar *path, EdFileInfo *info, const void *bytes, size_t n, bool force,
                         PlatErr *err);

/* Fault points, for tests only (the product code never calls this). The next save (only the next one) fails at
 * the point:
 *  ED_FAULT_WRITE         the write fails with PLAT_ERR_DISK_FULL after after_bytes bytes.
 *  ED_FAULT_FLUSH         the flush fails with PLAT_ERR_WRITE_FAULT.
 *  ED_FAULT_REPLACE       the replace does nothing and returns PLAT_ERR_ACCESS_DENIED.
 *  ED_FAULT_REPLACE_GONE  the replace deletes the target and returns PLAT_ERR_UNABLE_TO_MOVE_REPLACEMENT.
 *  ED_FAULT_STOP          the save stops after the flush, before the replace, and leaves the temporary file, as a
 *                         crash does (ED_SAVE_FAILED, PLAT_ERR_CANCELLED). */
typedef enum EdFault {
    ED_FAULT_NONE, ED_FAULT_WRITE, ED_FAULT_FLUSH, ED_FAULT_REPLACE, ED_FAULT_REPLACE_GONE, ED_FAULT_STOP
} EdFault;
void edfile_test_fault(EdFault kind, uint64_t after_bytes);

/* ---- indentation ----------------------------------------------------------------------------------------------- */

typedef struct EdIndent {
    bool tabs;                         /* the text uses tabs */
    int width;                         /* 2, 3, 4 or 8 */
} EdIndent;
/* Reads the first 2,000 lines. Without a clear result: 4 spaces. */
EdIndent ed_detect_indent(const EdText *t);

#endif
