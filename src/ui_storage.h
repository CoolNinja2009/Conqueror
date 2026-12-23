/* ui_storage.h: the storage graph (docs/plans/m25-storage-graph.md): the strip above the file list, its drop-down, the large
 * view (ui_storage_big.c) and the commands. The data comes from storescan.h. */
#ifndef CONQUEROR_UI_STORAGE_H
#define CONQUEROR_UI_STORAGE_H

#include "app.h"
#include "storescan.h"

/* The strip of tab t: a folder, a drive or This PC. Call it when ui_timeline_strip drew nothing. */
void ui_storage_strip(Tab *t);
/* The repository of tab t shows the Git timeline and not the storage graph (the choice of the drop-down). */
bool ui_storage_git_first(const wchar_t *root);
void ui_storage_choose_git(const wchar_t *root, bool git);    /* keeps the choice for this repository */
bool ui_storage_git_default(void);                            /* the start value for repositories without a choice */
void ui_storage_git_default_set(bool git);
/* The drop-down at the start of the strip, also for the Git timeline. */
void ui_storage_chooser(bool git, const wchar_t *root);

bool ui_storage_on(void);
void ui_storage_set_on(bool on);
void ui_storage_overlay(void);          /* with the overlays: the card, the menus and the large view */
bool ui_storage_menu_open(void);        /* a menu or the large view has the keys */
bool ui_storage_keys(void);             /* the keys of the strip, when its graph has the focus */
void ui_storage_open(StoreKind kind, const wchar_t *path);   /* the large view of a place */
bool ui_storage_place_of(const wchar_t *path, StoreKind *kind);   /* a folder or a drive on this PC */
bool ui_storage_run(int id, Tab *t, const char *const *argv, int argc, const wchar_t *folder);
void ui_storage_quit(void);

#endif
