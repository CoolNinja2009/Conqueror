/* sizes.h: folder sizes at a glance (Milestone 5). No Bare.
 *
 * The module owns a cache of folder totals (in memory, and in the folder_sizes table of state.db), a bounded
 * queue, two worker threads that call dirsize_scan, a subtree watcher thread, and the display text. The key of a
 * total is the volume serial number and the 64-bit file ID of the folder, so a rename or a move on the same
 * volume keeps the total. The UI thread never waits for the disk here: sizes_get, sizes_get_path and sizes_want
 * read and write memory only.
 *
 * Text is UTF-8 and uses the strings of docs/notes/m5-wording.md, "Folder sizes at a glance". Each size is
 * formatted with fmt_size (util.h), so folders and files use the same unit setting. */
#ifndef SPLORER_SIZES_H
#define SPLORER_SIZES_H

#include <stdbool.h>
#include <stdint.h>
#include <wchar.h>

typedef enum SizeState { SIZE_NONE, SIZE_CALCULATING, SIZE_COMPLETE, SIZE_PARTIAL, SIZE_UNAVAILABLE } SizeState;
typedef enum SizeWhy { SIZE_WHY_NONE, SIZE_WHY_AUTO_OFF, SIZE_WHY_ON_DEMAND, SIZE_WHY_CHANGED,
                       SIZE_WHY_DENIED, SIZE_WHY_OFFLINE, SIZE_WHY_GONE } SizeWhy;
typedef enum SizePlace { SIZE_PLACE_LOCAL, SIZE_PLACE_ON_DEMAND } SizePlace;

typedef struct SizeInfo {
    SizeState state; SizeWhy why;
    bool has_total;        /* bytes, files, folders, skipped are valid */
    bool cached;           /* the total was not calculated in this run */
    bool recalculating;    /* a new calculation is queued or in progress; the old total stays visible */
    bool auto_off;         /* automatic calculation is off (for the tooltip line) */
    uint64_t bytes, files, folders, skipped;
    uint32_t duration_ms;
} SizeInfo;

/* Call sizes_load after db_open, and sizes_free before db_close. wake (may be NULL) is called from other
 * threads when a visible value can change; it must be thread-safe (app_wake). */
void      sizes_load(void (*wake)(void));
/* Cancels all scans, stops the watcher and waits for the threads for 2 s at most. */
void      sizes_free(void);
/* The setting "sizes.auto", default on. */
bool      sizes_auto(void);
void      sizes_set_auto(bool on);
/* Changes when a visible value can change. */
uint64_t  sizes_revision(void);
/* Requests that wait or run now (for tests, and to know if more results will come). */
int       sizes_pending(void);
/* LOCAL only for a fixed drive with a letter outside a cloud sync root. No network access. */
SizePlace sizes_place(const wchar_t *dir);
/* Memory only. */
SizeInfo  sizes_get(uint32_t volume, uint64_t id);
/* Memory only; for search results (no automatic calculation). False if the path has no entry. */
bool      sizes_get_path(const wchar_t *path, SizeInfo *out);
/* A visible folder row. Call it each frame; it does no input or output. */
void      sizes_want(uint32_t volume, uint64_t id, const wchar_t *path, SizePlace place);
/* Calculate now and Recalculate: a forced request, also when automatic calculation is off. */
void      sizes_calculate(uint32_t volume, uint64_t id, const wchar_t *path);
/* Counted references to a subtree watch of a local folder (32 folders at most). */
void      sizes_watch(const wchar_t *dir);
void      sizes_unwatch(const wchar_t *dir);
/* Marks the folder at path and all its ancestors stale (a file operation of Conqueror ended). */
void      sizes_invalidate_path(const wchar_t *path);
/* keep[i] is false when paths[i] is the same as, or inside, another path of the list (case does not matter;
 * the first of equal paths is kept). Gives the number of kept paths. */
int       sizes_distinct_roots(const wchar_t *const *paths, int n, bool *keep);

/* Text from docs/notes/m5-wording.md. Make it each frame; do not keep it. */
void      sizes_cell_text(const SizeInfo *s, char *out, int cap);
void      sizes_spoken_text(const SizeInfo *s, char *out, int cap);
void      sizes_holds_text(const SizeInfo *s, char *out, int cap);    /* "1,204 files, 1 folder" (has_total) */
void      sizes_tooltip_text(const char *folder, const SizeInfo *s, char *out, int cap);

#endif
