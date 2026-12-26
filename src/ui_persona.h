/* ui_persona.h: the "What you are" item of the status line and its sheet. The item shows the title that the
 * classifier gives the user ("Programmer 71%"). A click opens the sheet: the first titles with their shares, the
 * reasons, the list of all titles and Scan again. The work is in persona.c and persona_scan.c. The command :whoami
 * opens the sheet. */
#ifndef CONQUEROR_UI_PERSONA_H
#define CONQUEROR_UI_PERSONA_H

#include <stdbool.h>

/* After db_open: loads the profile of the last scan. */
void ui_persona_init(void);
/* The item, as one element of a row (the status line, Liquid's header trail). It draws nothing when it is off. */
void ui_persona_chip(void);
/* Opens the sheet. scan: also starts a new scan. */
bool ui_persona_show(bool scan);
bool ui_persona_open(void);
void ui_persona_sheet(void);
/* The scan stops. */
void ui_persona_quit(void);

/* The first title of the last scan (persona_title_id and others), or -1 when the user made no scan. It starts no scan. */
int ui_persona_title(void);

/* The settings: the item is shown; the rude titles ("Gooner", "Pirate", ...) can be the result. */
bool ui_persona_on(void);
void ui_persona_set_on(bool on);
bool ui_persona_rude(void);
void ui_persona_set_rude(bool on);

#endif
