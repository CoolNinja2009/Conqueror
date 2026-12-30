/* tags.h: tags and color labels of files and folders, and smart folders (migration 14, docs/plans/m14-tags.md).
 *
 * A row is found by the volume and the file ID of the item, so a rename or a move on the same volume keeps its
 * tags. Where there is no ID (search results), the full path finds the row. When the ID finds a row with a
 * different path, the row takes the new path. When the path finds a row with a different ID, a program saved the
 * file through a new file, and the row takes the new ID.
 *
 * All rows are in memory: tags_find and tags_match_path do not touch the disk, so the file list can ask in each
 * frame and the search worker can ask for each item. Changes are written on the writer thread of the database.
 * All functions can be called from any thread. */
#ifndef SPLORER_TAGS_H
#define SPLORER_TAGS_H

#include <stdbool.h>
#include <stdint.h>
#include <wchar.h>

#define TAGS_PATH 1024
#define TAGS_TEXT 256          /* the tags of one item, UTF-8, with ';' between them */
#define TAG_NAME 64            /* one tag, UTF-8 */

enum { TAG_LABEL_NONE = 0, TAG_LABEL_RED, TAG_LABEL_ORANGE, TAG_LABEL_YELLOW, TAG_LABEL_GREEN, TAG_LABEL_BLUE,
       TAG_LABEL_PURPLE, TAG_LABEL_GRAY, TAG_LABELS };

typedef struct TagKey {
    wchar_t path[TAGS_PATH];   /* the full path */
    uint32_t volume;
    uint64_t file_id;
    bool has_id;               /* volume and file_id are real (not the name hash of a search result) */
} TagKey;

typedef struct TagInfo {
    int label;                 /* TAG_LABEL_* */
    char tags[TAGS_TEXT];      /* "Work;Urgent" ("" none) */
} TagInfo;

/* "red", ..., "gray"; "none" for 0. tags_label_parse: the number of a name (any case), or -1. */
const char *tags_label_name(int label);
const char *tags_label_title(int label);   /* "Red", ..., "Gray"; "None" */
int tags_label_parse(const char *name);

/* Fills a key by opening the item (attributes only). False if it cannot be opened. */
bool tags_identify(const wchar_t *path, TagKey *k);

void tags_load(void);          /* after db_open */
void tags_free(void);

/* The label and the tags of the item, from memory. False: it has none. A rename or a new ID is remembered. */
bool tags_find(const TagKey *k, TagInfo *out);
/* The same by the path only (dir and name, any case), for the search worker: no change is made. tags_lower gets
 * the tags in lower case with ';' between them. */
bool tags_match_path(const wchar_t *dir, int dir_len, const wchar_t *name, int name_len, int *label,
                     wchar_t *tags_lower, int cap);
uint64_t tags_revision(void);  /* changes with each change of a label or a tag */
int tags_count(void);          /* items with a label or a tag */
bool tags_has(const char *tags, const char *tag);   /* the list has the tag (any case) */

/* Changes. names: one or more tags with ',' or ';' between them. */
void tags_set_label(const TagKey *k, int label);
void tags_add(const TagKey *k, const char *names);
void tags_remove(const TagKey *k, const char *names);   /* NULL or "all": all the tags */

/* Items were renamed or moved in one step ("a" to "b" and "b" to "c" too): the rows of the items and of all that is in them take
 * the new paths. An item on a different volume has a new file ID there: its row takes that ID when tags_find gets it. A NULL path
 * is left out. Not for copies. True: a row changed. */
bool tags_moved(const wchar_t *const *from, const wchar_t *const *to, int n);

/* The tags in use, the most frequent first. Returns how many (at most max). counts may be NULL. */
int tags_all(char (*out)[TAG_NAME], int *counts, int max);

/* Smart folders: a saved search, shown in the sidebar. folder "" is all the search folders (Home). */
typedef struct SmartFolder {
    char name[TAG_NAME];
    wchar_t folder[TAGS_PATH];
    char query[256];
} SmartFolder;
int  smart_count(void);
bool smart_get(int i, SmartFolder *out);
int  smart_find(const char *name);       /* the index, or -1 (any case) */
bool smart_save(const char *name, const wchar_t *folder, const char *query);   /* adds, or replaces the same name */
bool smart_remove(const char *name);
uint64_t smart_revision(void);

#endif
