/* ui_props.h: the Properties sheet and the "Open with" sheet of Conqueror. Only for a system that has no such dialogs of
 * its own (Linux). On Windows the shell shows them. */
#ifndef CONQUEROR_UI_PROPS_H
#define CONQUEROR_UI_PROPS_H

#include <stdbool.h>
#include <wchar.h>

#ifdef _WIN32
#include "app.h"
/* items: all in the same folder */
static inline bool ui_props_run(const wchar_t *const *paths, int n) { return n == 1 ? shell_properties(paths[0]) : shell_verb("properties", NULL, paths, n); }
static inline bool ui_openwith_run(const wchar_t *const *paths, int n) { return n > 0 && shell_verb("openas", NULL, paths, 1); }
static inline bool ui_props_open(void) { return false; }
static inline void ui_props_sheet(void) {}
static inline void ui_props_quit(void) {}
#else
bool ui_props_run(const wchar_t *const *paths, int n);      /* opens Properties for the items */
bool ui_openwith_run(const wchar_t *const *paths, int n);   /* opens "Open with" for the items */
bool ui_props_open(void);                                   /* one of the two sheets is open */
void ui_props_sheet(void);                                  /* draws the open sheet */
void ui_props_quit(void);                                   /* stops the scan and waits for the work */
#endif

#endif
