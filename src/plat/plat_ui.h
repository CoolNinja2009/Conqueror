/* plat_ui.h: what the UI asks of the system outside its window (see plat_base.h): the thread setup for OLE, the
 * owner window for system dialogs, opening items through the shell, and input state that the framework does not
 * report. */
#ifndef CONQUEROR_PLAT_UI_H
#define CONQUEROR_PLAT_UI_H

#include "plat_base.h"

/* The UI thread's COM and OLE setup (drag and drop, the clipboard). Call at start; plat_ui_thread_end at exit. */
void  plat_ui_thread_begin(void);
void  plat_ui_thread_end(void);

/* The active window of this thread, as the owner for a system dialog (an opaque value; NULL: no owner). */
void *plat_ui_owner(void);

/* Opens file through the shell, as a double-click does (verb NULL: the default verb; "open": open). args and dir
 * may be NULL. owned: the active window owns any dialog that it shows. True when the shell started it. */
bool  plat_ui_shell_open(const PlatChar *verb, const PlatChar *file, const PlatChar *args, const PlatChar *dir, bool owned);

/* True while the left or right mouse button is down, in any window. */
bool  plat_ui_mouse_button_held(void);
/* True while the Menu key is down and a window of this process is in front. */
bool  plat_ui_menu_key_held(void);

/* The name that the shell shows for a path ("Documents", "Local Disk (C:)"). False when it has none. */
bool  plat_ui_display_name(const PlatChar *path, PlatChar *out, int cap);

#endif
