/* ui_plugins.h: plugins in the app (docs/plans/m14-workspaces.md, section 3), and the :portable command (section 4).
 * The model is plugins.c; a plugin command runs through the rule run of ui_rules.c (ui_rules_run_plugin).
 *
 * - Commands: each command of a plugin that runs is a registry entry ":<id> <word>" with an id from UC_PLUGIN_BASE
 *   (cmd_register_extra).
 * - Columns, previewers and sidebar sections run their script on a script thread with no_commands, 2 s and 32 MB,
 *   and show what the script gives with conqueror.put.
 * - The Plugins sheet lists the plugins; the review sheet shows what a plugin adds and the text of its files, with
 *   Trust this version, Trust the publisher (a good signature) and Keep off. Esc is Keep off. */
#ifndef CONQUEROR_UI_PLUGINS_H
#define CONQUEROR_UI_PLUGINS_H

#include "app.h"

#include "command_icons.h"

void ui_plugins_init(void);     /* after db_open and ui_commands_init: reads the plugin folder */
void ui_plugins_update(void);   /* each frame: the script runs and the watch of the plugin folder */
void ui_plugins_quit(void);     /* stops the runs and frees the plugins (before db_close) */

/* A command of a plugin (id >= UC_PLUGIN_BASE), from ui_cmd_run. */
bool ui_plugins_run(int id, Tab *t, const char *const *argv, int argc, const wchar_t *const *paths, int n);

void ui_plugins_show(void);                 /* :plugin show */
bool ui_plugins_review(const char *id);     /* :plugin review [<id>]: NULL, the first plugin that needs a review */
bool ui_plugins_off(const char *id);        /* :plugin off <id> */
void ui_plugins_reload(bool toast);         /* :plugin reload */
bool ui_plugins_open_folder(void);          /* :plugin folder */
bool ui_plugins_new(const char *id);        /* :plugin new [<id>] */
bool ui_plugins_portable(const char *word); /* :portable [on|off] */

bool ui_plugins_sheet_open(void);
void ui_plugins_sheet(void);                /* after the overlays */

/* The file list (ui_files.c): the header cells and the cells of the plugin columns of a tab, after the Git column. */
void ui_plugins_header(Tab *t);
void ui_plugins_cells(Tab *t, const FsEntry *e);
/* Quick look (ui_quick.c): true when a previewer of a plugin that runs has this file; it then draws the preview. */
bool ui_plugins_preview(const wchar_t *path);
/* The sidebar (ui_side.c): the sections of plugins. section draws the heading of a section. */
void ui_plugins_side(bool (*section)(const char *label));   /* section draws the header. False: the group shows no rows */
const char *ui_plugins_side_label(int i);     /* the groups that plugins add now, NULL after the last one */

#endif
