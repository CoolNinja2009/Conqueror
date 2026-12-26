/* setfind.h: the search of Settings (ui_settings.c): how well a row matches what the user typed. No UI (tests/test_setfind.c). */
#ifndef CONQUEROR_SETFIND_H
#define CONQUEROR_SETFIND_H

/* 0: no match. Each word must be in the title, the help, the group or the page, or have another word for the same thing in the title
 * or the group ("night" finds "Dark or light"). A higher number is a better match. Any text but the query may be NULL. */
int setfind_score(const char *query, const char *title, const char *help, const char *group, const char *page);

#endif
