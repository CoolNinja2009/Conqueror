/* ui_settings.h: what the pages of Settings share. The panel is ui_settings.c; a page with much of its own code has its own file. */
#ifndef CONQUEROR_UI_SETTINGS_H
#define CONQUEROR_UI_SETTINGS_H

#include "app.h"

void ui_settings_open_about(void);
void ui_settings_close(void);

/* For a row that a page draws by itself, so that the search of Settings finds it: call it in the box of the row. */
bool ui_settings_note(const char *title, const char *help);
void ui_settings_heading(const char *text);
/* A card that holds the rows of one subject: UI_SETTINGS_CARD() { rows } */
#define UI_SETTINGS_CARD() bare_column(.width = BARE_GROW, .padding = 4, .gap = 0, .radius = L.liquid ? 14.0f : 6.0f, \
                                       .color = L.liquid ? BARE_RGBA(255, 255, 255, L.dark ? 10 : 60) : L.panel, .border = 1, \
                                       .border_color = L.hairline)
void ui_settings_divider(void);
/* True when the user clicked it. button NULL: the row has only text. */
bool ui_settings_toggle(BareId id, const char *title, const char *help, bool on, bool enabled);
bool ui_settings_action(BareId id, const char *title, const char *help, const char *button);

#endif
