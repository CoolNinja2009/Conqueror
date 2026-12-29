/* rename.h: renaming many items at once. A plan turns each item's name into its new one by a rule, says which can't
 * be renamed and why, and applies nothing; rename_apply then renames the ones that can, in an order that works
 * when new names are names other items have now (a chain a->b, b->c, or a swap), through a temporary name where
 * needed. Nothing is ever replaced: a name taken by something outside the batch is refused. No UI here.
 *
 * The rule, in order: the new name (if given) replaces each name's stem, with a run of # as the number
 * ("Trip ###" -> Trip 001, Trip 002...) or, with no #, " (n)" added when there's more than one item; then find and
 * replace; then the change of case. The extension is kept unless include_ext says the rule reaches it. A folder's
 * whole name is its stem.
 *
 * Cases for tests/test_rename.c, each in its own fixture folder:
 *  - three files, new name "Trip ###", start 1: Trip 001.jpg, Trip 002.jpg, Trip 003.jpg, extensions kept
 *  - new name "Trip" with no #: "Trip (1)", "Trip (2)"; a single item gets "Trip" with no number
 *  - find "IMG_" replace "": prefix removed; match_case off finds "img_" too, on does not
 *  - find "." with include_ext off never touches the extension; with it on it does
 *  - lower, UPPER and Title case, with Cyrillic and accented names (Title: "my holiday photo" -> "My Holiday Photo")
 *  - a name that ends up the same is RENAME_SAME and isn't touched on disk
 *  - two items that would get the same name: both RENAME_DUPLICATE, neither renamed
 *  - a new name taken by a file outside the batch: RENAME_TAKEN, and that file is untouched
 *  - a swap: a.txt -> b.txt and b.txt -> a.txt both succeed and the contents follow
 *  - a chain: 1 -> 2, 2 -> 3, 3 -> 4 all succeed
 *  - a change of case alone (photo.JPG -> photo.jpg) succeeds
 *  - a name Windows refuses (a ':' from the replacement, "CON", a trailing dot): RENAME_INVALID
 *  - one item locked open by the test (no FILE_SHARE_DELETE): its error is reported, the others are renamed, and no
 *    temporary name is left behind
 *  - items from two different folders in one batch
 */
#ifndef SPLORER_RENAME_H
#define SPLORER_RENAME_H

#include <stdbool.h>
#include <stdint.h>
#include <wchar.h>

typedef enum RenameCase {
    RENAME_CASE_KEEP = 0,
    RENAME_CASE_LOWER,
    RENAME_CASE_UPPER,
    RENAME_CASE_TITLE
} RenameCase;

typedef struct RenameRule {
    const wchar_t *name;        /* NULL or "": keep each name; else the new stem, # runs for the number */
    int start;                  /* the first number (0 is taken as 1) */
    const wchar_t *find;        /* NULL or "": nothing replaced */
    const wchar_t *replace;     /* NULL: "" */
    bool match_case;
    bool include_ext;           /* the rule reaches the extension too */
    RenameCase change_case;
} RenameRule;

typedef enum RenameIssue {
    RENAME_OK = 0,              /* will be renamed */
    RENAME_SAME,                /* the new name is the name it has: left alone */
    RENAME_INVALID,             /* Windows refuses the name (see ops_check_name) */
    RENAME_DUPLICATE,           /* another item in the batch would get the same name in the same folder */
    RENAME_TAKEN                /* something outside the batch has that name there */
} RenameIssue;

/* For each of paths[0..n): its new name (out[i], malloc'd, free with free; NULL only when out of memory) and its
 * issue. folder[i]: paths[i] is a folder; NULL: ask the disk (which cannot tell it for a remote path).
 * Else reads the disk only to see what's taken. Returns how many are RENAME_OK. */
int rename_plan(const wchar_t *const *paths, int n, const bool *folder, const RenameRule *rule, wchar_t **out,
                RenameIssue *issue);

/* Renames paths[i] to names[i] (in its own folder) for each i whose names[i] is not NULL. errors[i]: 0 or the Win32
 * error for that item, which then keeps its old name. now[i] (may be NULL): where each item is afterwards,
 * malloc'd. Returns how many were renamed. */
int rename_apply(const wchar_t *const *paths, const wchar_t *const *names, int n, uint32_t *errors, wchar_t **now);

#endif
