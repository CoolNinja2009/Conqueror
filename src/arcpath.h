/* arcpath.h: checking archive entry paths before extraction. An archive can name an entry with absolute paths,
 * drive letters, "..", Windows device names or reserved characters. arc_path_check turns one entry name into a
 * relative path using backslashes, or refuses it with the reason. arc_path_inside checks the disk after the path
 * has been resolved through existing folders and links, so a junction planted by an earlier entry cannot make a
 * later entry land outside the extraction folder. No file is written here. */
#ifndef SPLORER_ARCPATH_H
#define SPLORER_ARCPATH_H

#include <stdbool.h>
#include <stddef.h>
#include <wchar.h>
#include "ops.h"

#define ARC_PATH_MAX_CHARS 32000

typedef enum ArcPath {
    ARC_PATH_OK = 0,
    ARC_PATH_EMPTY,      /* nothing left after dropping empty and "." components */
    ARC_PATH_ABSOLUTE,   /* a leading separator, a drive (C:x, C:\x), UNC or \\?\ / \\.\ */
    ARC_PATH_TRAVERSAL,  /* a ".." component anywhere */
    ARC_PATH_BAD_NAME,   /* a component ops_check_name refuses (see why) */
    ARC_PATH_TOO_LONG    /* longer than 32,000 characters, or cap too small */
} ArcPath;

/* Checks one archive entry name: "/" and "\" are separators and are written as "\"; empty and "." components
 * are dropped. On ARC_PATH_OK, out holds the relative path, NUL-terminated. why (may be NULL) receives the
 * OpsName reason when the result is ARC_PATH_BAD_NAME, and OPS_NAME_OK otherwise. out[0] is set to 0 on failure
 * when cap > 0. */
ArcPath arc_path_check(const wchar_t *entry, wchar_t *out, size_t cap, OpsName *why);

/* Whether root\rel stays inside root on disk, following existing links and junctions: opens the deepest part
 * of root\rel that exists (FILE_FLAG_BACKUP_SEMANTICS) and compares GetFinalPathNameByHandleW of it with root's
 * final path, case-insensitively and requiring a separator after root (so C:\out does not contain C:\outside).
 * rel is a relative path (as returned by arc_path_check); absolute paths and ".." components return false, and so
 * does a part of it that exists but can't be opened (a junction to a missing or unreadable folder). */
bool arc_path_inside(const wchar_t *root, const wchar_t *rel);

#endif
