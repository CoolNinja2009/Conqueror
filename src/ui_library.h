/* ui_library.h: the Library view: Films, Series and Music (docs/plans/m23-media-library.md). It shows in the tab in place of the
 * folder, as the Clean screen does, through ui_tools.c. */
#ifndef CONQUEROR_UI_LIBRARY_H
#define CONQUEROR_UI_LIBRARY_H

#include "app.h"

typedef enum LibPage { LIB_PAGE_LAST = -1, LIB_PAGE_FILMS, LIB_PAGE_SERIES, LIB_PAGE_MUSIC, LIB_PAGES } LibPage;

bool ui_library_open(Tab *t, LibPage page);   /* LIB_PAGE_LAST: the page of the last time */
void ui_library_open_folders(Tab *t);         /* the view with its folder sheet */
bool ui_library_on(const Tab *t);             /* the tab t has the view */
void ui_library_close(const Tab *t);          /* hides the view when the tab t has it */
bool ui_library_shown(void);                  /* the active tab shows it */
void ui_library_frame(void);                  /* each frame: the tab check, the drives */
void ui_library_quit(void);
void ui_library_view(void);
bool ui_library_keys(void);                   /* true when a key was used */
bool ui_library_sheet_open(void);
void ui_library_sheet(void);

bool ui_library_side_on(void);                /* the row in the sidebar (Settings > Layout, side.library) */
void ui_library_side_set(bool on);

#endif
