/* ui_openalways.h: the sheet "Always open with", and the open of a media file with the app that the user chose there. */
#ifndef CONQUEROR_UI_OPENALWAYS_H
#define CONQUEROR_UI_OPENALWAYS_H

#include <stdbool.h>
#include <wchar.h>

bool ui_openalways_run(const wchar_t *path);     /* opens the sheet for a video, a song or a picture */
bool ui_openalways_open(void);
void ui_openalways_sheet(void);
/* Opens the file with its chosen app. False: there is no choice, or the app is gone (with a toast): open it as before. */
bool ui_openalways_start(const wchar_t *path);

#endif
