/* ui_seeds.h: seeds in the window: the view `:seeds`, the sheets, the marks and the guards for sources (docs/plans/m27-seeds.md,
 * docs/notes/seeds-wording.md). seedview.h has the state and the jobs, and ConquerorSeeds does the work. */
#ifndef CONQUEROR_UI_SEEDS_H
#define CONQUEROR_UI_SEEDS_H

#include "app.h"
#include "seedview.h"

#define IC_SEED 0xE8BEu                    /* Leaf */
#define IC_UNDO 0xE7A7u

bool ui_seeds_available(void);             /* this system can hold seeds, and the helper is there */
void ui_seeds_frame(void);                 /* each frame, before the UI */
void ui_seeds_quit(void);                  /* the helper goes on */

/* The view. */
bool ui_seeds_open(Tab *t);
bool ui_seeds_on(const Tab *t);
void ui_seeds_close(const Tab *t);
bool ui_seeds_shown(void);
void ui_seeds_view(void);
bool ui_seeds_keys(void);
bool ui_seeds_sheet_open(void);
void ui_seeds_sheet(void);

/* The actions. */
bool ui_seeds_shrink(const wchar_t *const *paths, int n);                 /* opens the sheet */
bool ui_seeds_back(const wchar_t *const *paths, int n);                   /* the seeds at the paths and below them */
bool ui_seeds_back_all(void);
bool ui_seeds_check(void);
bool ui_seeds_pack(const wchar_t *const *paths, int n, const wchar_t *folder);     /* folder: where the packet goes, or NULL */
bool ui_seeds_plant(const wchar_t *packet);                               /* opens the sheet. NULL: asks for a file */
bool ui_seeds_is_packet(const wchar_t *path);

/* For the lists and the menus. */
bool ui_seeds_has(const wchar_t *const *paths, int n);                    /* a seed is at one of the paths, or below it */
bool ui_seeds_links(const wchar_t *const *paths, int n);                   /* a seed at or below a path has a link, so a packet can have it */
bool ui_seeds_can(Tab *t);                                                /* the selection has a folder or a file that could be a seed */
bool ui_seeds_near(const wchar_t *dir);                                   /* dir is in a folder with seeds, or such a folder is below it */
bool ui_seeds_covers(const wchar_t *dir);                                 /* the files of dir are not in a cloud */
bool ui_seeds_mark(const Tab *t, const FsEntry *e);                       /* draws the leaf. False: it is no seed */
bool ui_seeds_line(const wchar_t *path, char *out, int cap);              /* one line for the preview pane. False: it is no seed */
void ui_seeds_opens(const wchar_t *path);                                 /* a program opens it: a large seed needs a word */
bool ui_seeds_play_from(const wchar_t *path, wchar_t *out, int cap);      /* the copy that a player can read in its place */

/* Seeds need the sources that the user wants to delete or replace. True: a sheet asks, and go(ctx) or drop(ctx) comes later. */
typedef enum UiSeedsWhat { UI_SEEDS_DELETE, UI_SEEDS_DELETE_PERMANENT, UI_SEEDS_REPLACE } UiSeedsWhat;
bool ui_seeds_asks(const wchar_t *const *paths, int n, UiSeedsWhat what, void (*go)(void *ctx), void (*drop)(void *ctx), void *ctx);
bool ui_seeds_needs(const wchar_t *const *paths, int n);                  /* the same question without a sheet, for a rule */
int  ui_seeds_lost(const wchar_t *const *paths, int n);                   /* the seeds outside the items that have no other good source */
bool ui_seeds_uses(const wchar_t *path);                                  /* path has a source of a seed in it, also when there is another one */
/* For an action that has no place for a question (Undo, a restore): true: go on, and the helper has let the items go. False: a message
 * tells the user what to do first. */
bool ui_seeds_free_or_say(const wchar_t *const *paths, int n);
void ui_seeds_changed(const wchar_t *const *paths, int n, bool for_good);  /* after a delete or a replace. for_good: not in the Recycle Bin */
/* Before Conqueror moves, renames or ejects items: the helper closes the sources in them. */
void ui_seeds_let_go(const wchar_t *const *paths, int n);
void ui_seeds_moved(const wchar_t *from, const wchar_t *to);              /* after it */
/* Before and after a delete: Undo makes the seeds again. ctx from the first call goes to the second. bin: a delete to the Recycle Bin.
 * Windows puts a folder with seeds in it there, but it deletes a seed that is an item of the list for good, without a word. ctx has
 * only such seeds then (NULL: none). recycled: where the other items are now (NULL: a permanent delete). */
void *ui_seeds_before_delete(const wchar_t *const *paths, int n, bool bin);
bool ui_seeds_after_delete(void *ctx, const wchar_t *const *paths, const wchar_t *const *recycled, int n, const char *what);      /* true: there is an Undo record */
bool ui_seeds_not_in_bin(const wchar_t *const *paths, int n);             /* one of the items is such a seed */

/* The transfer panel. */
bool ui_seeds_panel_wanted(void);
void ui_seeds_panel(void);

/* Settings. */
int  ui_seeds_again_days(void);
void ui_seeds_set_again_days(int days);
bool ui_seeds_guard(void);
void ui_seeds_set_guard(bool on);
int  ui_seeds_places(void);                /* the number of folders that the user added */
void ui_seeds_clear_places(void);

/* ---- between ui_seeds.c and ui_seeds_sheet.c ---- */
void sd_text(const char *s, float size, BareColor c, bool strong);
void sd_place_text(const SeedSrc *s, char *out, int cap);                 /* "Copy in D:\Backup", "In game.zip", "github.com" */
const char *sd_no_text(PlatSeedNo no);
void sd_fault_text(const SeedJob *j, char *out, int cap);
BareColor sd_health_color(SeedHealth h);
const char *sd_health_text(SeedHealth h);
const wchar_t *sd_state_dir(void);
const SeedView *sd_view(void);             /* the state of this frame, or NULL */
/* Follows a group: a toast at its end, or go/drop when they are set. title: the name for the panel. */
void sd_follow(int64_t group, SeedJobKind kind, const char *title, bool keep_ids, void (*go)(void *ctx), void (*drop)(void *ctx), void *ctx);
bool sd_sheet_open(void);
void sd_sheet(void);
void sd_sheet_frame(void);
void sd_sheet_quit(void);

#endif
