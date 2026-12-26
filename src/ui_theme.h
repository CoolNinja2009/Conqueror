/* ui_theme.h: the themes of the user over the built-in appearances (docs/theme-sdk/README.md): the list, the theme in
 * use, the start after a wrong theme, the commands of :appearance and the theme part of Settings > Appearance. */
#ifndef CONQUEROR_UI_THEME_H
#define CONQUEROR_UI_THEME_H

#include "theme.h"
#include <wchar.h>

/* A theme that is in the program (themes/), or NULL. */
const Theme *ui_theme_builtin(const char *id);
/* At start, after the appearance is known and before the first look_update. */
void ui_theme_load(void);
void ui_theme_frame(void);                        /* each frame: a tried file that changed, the end of the start check */
void ui_theme_quit(void);                         /* before the database closes */
void ui_theme_off(void);                          /* the user chose a built-in appearance */

/* The commands. False with a message when it did not work. */
bool ui_theme_use(const char *name);              /* an id or a name */
bool ui_theme_try(const wchar_t *path);           /* use a file where it is, and read it again after each change */
bool ui_theme_import(const wchar_t *path);        /* NULL: ask for the file */
bool ui_theme_export(void);
bool ui_theme_save(const char *name);
bool ui_theme_undo(void);                         /* the appearance before the last change */
const wchar_t *ui_theme_folder(void);             /* it exists after the call */

/* The start: does the last look draw on the processor (TP_DRAWING)? This is known before the saved state is open, from an empty file next to
 * it, because the GPU device is made first. ui_theme_note_start keeps the file correct: call it in each frame. */
bool ui_theme_starts_on_processor(void);
void ui_theme_note_start(void);

void ui_theme_page(void);                         /* the cards and the settings of the theme, in Settings */
int  ui_theme_check_file(const wchar_t *path);    /* Conqueror --check-theme <file>: writes the report; the exit code */

#endif
