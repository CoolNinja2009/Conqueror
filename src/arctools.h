/* arctools.h: portable archive utilities (no Win32 headers, no 7z.dll needed).
 * - Wildcard include/exclude mask matching (WinRAR/7-Zip semicolon-separated globs)
 * - CRC-32 (IEEE 802.3)
 * - Archive format capability table (read, write, edit, encrypt, headers, solid, split, comment, repair)
 * - Archive extension detection and stem helper (covers all 7-Zip formats)
 * - Safe ZIP comment read/write (sibling temporary file + replace)
 * - Safe ZIP Central Directory repair (writes a new repaired archive, leaves original untouched)
 * - Split / Combine files (.001, .002, ...)
 * - Session-only in-memory password keyring (wiped on quit, never persisted to disk) */
#ifndef SPLORER_ARCTOOLS_H
#define SPLORER_ARCTOOLS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <wchar.h>

#include "arc/engine.h"

/* ---- CRC-32 ------------------------------------------------------------------------------------------ */

uint32_t arc_crc32_update(uint32_t crc, const void *data, size_t len);
uint32_t arc_crc32_bytes(const void *data, size_t len);

/* ---- Wildcard masks ---------------------------------------------------------------------------------- */

/* Returns true if `path` matches any semicolon-separated glob pattern in `mask` (case-insensitive, '*' and '?').
 * A pattern without '\' or '/' matches the leaf name OR any path component; a pattern with a separator matches the
 * full relative path. Empty/NULL mask returns `empty_val`. */
bool arc_mask_match(const wchar_t *mask, const wchar_t *path, bool empty_val);

/* Returns true when `path` passes both include_mask (empty = include all) and exclude_mask (empty = exclude none). */
bool arc_filter_allows(const wchar_t *include_mask, const wchar_t *exclude_mask, const wchar_t *path);

/* ---- Format detection & capability table ------------------------------------------------------------- */

typedef struct ArcFormatCaps {
    const wchar_t *ext;         /* canonical extension without dot: "zip", "7z", "tar.gz", ... */
    const char *label;          /* display name: "ZIP", "7z", "RAR", "ISO", ... */
    ArcKind kind;               /* writable ArcKind, or 0 for read-only */
    bool can_write;
    bool can_edit;              /* add/rename/delete/mkdir in place */
    bool can_encrypt;
    bool can_encrypt_headers;
    bool can_solid;
    bool can_split;
    bool can_comment;
    bool can_repair;
    bool is_multi_stream;       /* tar.gz / tar.bz2 / tar.xz / tar.zst */
} ArcFormatCaps;

/* Detects the archive format capabilities from a filename or path. Returns NULL when not a recognized archive. */
const ArcFormatCaps *arc_caps_for_name(const wchar_t *name);

/* True for any archive extension that Conqueror / 7z.dll can open. */
bool arc_is_archive_ext(const wchar_t *name);

/* Strips the archive extension (including compound ones like .tar.gz, .7z.001, .part1.rar). */
void arc_stem_of(const wchar_t *leaf, wchar_t *out, int cap);

/* Canonical extension and short display name for a writable ArcKind. */
const wchar_t *arc_kind_ext(ArcKind k);
const char *arc_kind_label(ArcKind k);

/* True for a split first volume (.001, .zip.001, .7z.001). */
bool arc_is_split_first(const wchar_t *name);

/* True for a ZIP-family archive (.zip, .jar, .apk, .xpi, .epub, .whl, .nupkg, .docx-like excluded). */
bool arc_is_zip_ext(const wchar_t *name);

/* ---- ZIP archive comment (read/write safely) --------------------------------------------------------- */

/* Reads the End-of-Central-Directory comment from a ZIP file into malloc'd UTF-16 buffer (NULL if none).
 * Returns true on valid ZIP (even with empty comment). */
bool arc_zip_read_comment(const wchar_t *zip_path, wchar_t **out_comment, uint32_t *out_err);

/* Safely rewrites the EOCD comment of a ZIP file via a sibling temporary file + atomic replace.
 * Original file is never modified in place; preserves existing data verbatim. */
bool arc_zip_set_comment(const wchar_t *zip_path, const wchar_t *comment, uint32_t *out_err);

/* ---- Safe ZIP Central Directory repair --------------------------------------------------------------- */

typedef struct ArcRepairResult {
    bool ok;
    uint32_t recovered;
    uint32_t skipped;
    uint32_t error;             /* PlatErr on I/O failure */
    uint64_t bytes_out;
} ArcRepairResult;

/* Scans `src_zip` for valid local file headers (PK\x03\x04), copies recoverable entries into `dst_zip`, and writes
 * a fresh Central Directory + EOCD. Never modifies `src_zip`. */
ArcRepairResult arc_zip_repair(const wchar_t *src_zip, const wchar_t *dst_zip,
                               void (*progress)(void *user, uint64_t done, uint64_t total),
                               bool (*cancelled)(void *user), void *user);

/* ---- Split & Combine files (.001, .002, ...) --------------------------------------------------------- */

typedef struct ArcSplitResult {
    bool ok;
    bool cancelled;
    uint32_t parts;
    uint32_t error;
    uint64_t bytes;
    uint32_t crc32;
} ArcSplitResult;

/* True when a split with this prefix would write over a file, or leave an old part after its last one. */
bool arc_split_taken(const wchar_t *out_prefix, uint64_t total, uint64_t part_size);

/* replace: false gives PLAT_ERR_ALREADY_EXISTS when arc_split_taken is true. true also deletes the last parts of an
 * older split that had more parts. */
ArcSplitResult arc_file_split(const wchar_t *src, const wchar_t *out_prefix, uint64_t part_size, bool replace,
                              void (*progress)(void *user, uint64_t done, uint64_t total),
                              bool (*cancelled)(void *user), void *user);

/* replace: false gives PLAT_ERR_ALREADY_EXISTS when out_path is there. A missing part in the middle gives
 * PLAT_ERR_FILE_NOT_FOUND with parts set to the last part before it. */
ArcSplitResult arc_file_combine(const wchar_t *first_part, const wchar_t *out_path, bool replace,
                                void (*progress)(void *user, uint64_t done, uint64_t total),
                                bool (*cancelled)(void *user), void *user);

/* ---- Session-only password keyring (in memory only, wiped on exit) ----------------------------------- */

#define ARC_VAULT_MAX 16

void arc_vault_add(const wchar_t *pw);
void arc_vault_remove(int index);
void arc_vault_clear(void);
int  arc_vault_count(void);
/* Copies password at index into buf (NUL-terminated). Caller must securely zero buf when done. */
bool arc_vault_get(int index, wchar_t *buf, int cap);
/* Formats a masked label ("•••••• (8 chars)") without exposing plaintext. */
bool arc_vault_label(int index, char *out, int cap);

#endif
