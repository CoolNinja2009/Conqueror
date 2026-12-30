/* ui_clean_pc.h: what ui_clean.c uses of the pages Windows, Apps and Startup (ui_clean_pc.c), and what those pages use of ui_clean.c. */
#ifndef CONQUEROR_UI_CLEAN_PC_H
#define CONQUEROR_UI_CLEAN_PC_H

#include <stdbool.h>

typedef enum CleanPage { CP_FILES = 0, CP_WINDOWS, CP_APPS, CP_STARTUP } CleanPage;
#define CP_PAGES 4
const char *clean_page_text(CleanPage p);

void clean_pc_show(CleanPage p);           /* the page opens: its list is read again on a worker */
void clean_pc_body(CleanPage p);           /* below the title bar */
bool clean_pc_keys(CleanPage p);
bool clean_pc_sheet_open(void);
void clean_pc_sheet(bool esc);
void clean_pc_frame(void);                 /* each frame, also with a closed screen: the end of an uninstall */
void clean_pc_close(void);                 /* the screen closes: no sheet stays */
void clean_pc_quit(void);

/* ui_clean.c: a scan for what the app left, on the page Files. False when a run works. */
bool ui_clean_left(const char *app);

#endif
