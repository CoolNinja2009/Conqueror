/* dialog_catch.h: the Open and Save dialogs that ConquerorDialog.dll does not get (docs/notes/file-dialogs.md). */
#ifndef CONQUEROR_DIALOG_CATCH_H
#define CONQUEROR_DIALOG_CATCH_H

#include <windows.h>

/* Starts to catch the dialogs of all apps on the desktop of this thread, which must handle its messages. dir: the folder of
 * Conqueror.exe, with the last backslash. A second call does nothing. */
void catch_start(const wchar_t *dir);
/* Stops. A dialog that is hidden now comes back. */
void catch_stop(void);

/* fm_helper.c has these two. */
void helper_log(const char *fmt, ...);
void helper_front(HWND h);

#endif
