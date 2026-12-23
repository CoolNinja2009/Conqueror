/* desktop.h: MIME types and applications of the desktop (shared-mime-info, .desktop files, mimeapps.list). UTF-8 paths. */
#ifndef CONQUEROR_LX_DESKTOP_H
#define CONQUEROR_LX_DESKTOP_H

#include "linux.h"

/* The MIME type of a file name ("inode/directory" for a folder, "application/octet-stream" when it is not known). path: when
 * not NULL, a file with no known name is a text or a program by its first bytes. The text stays valid. */
const char *lx_mime(const char *name, const char *path, bool folder);
/* The description of a type for people ("PDF document"), or "". */
void lx_mime_text(const char *mime, char *out, size_t cap);

typedef struct LxApp {
    char id[200];                              /* "org.gnome.TextEditor.desktop" */
    char file[512];                            /* the .desktop file */
    char name[128], icon[256], exec[1024], dir[256];
    bool terminal, hidden;
} LxApp;
bool lx_app_read(const char *id_or_file, LxApp *out);
/* The application that opens the type. False when there is none. */
/* An application of the desktop starts this program, and not in a terminal. */
bool lx_app_runs(const char *program);
bool lx_app_default(const char *mime, LxApp *out);
/* All applications for the type, the default first. Free the list with free(). */
int  lx_apps_for(const char *mime, LxApp **out);
/* All applications that show in a menu and take a file, by name. Free the list with free(). */
int  lx_apps_all(LxApp **out);
int  lx_apps_menu(LxApp **out);                /* also those that take no file */
/* Makes the application the default for the type in the mimeapps.list of the user. */
bool lx_app_set_default(const char *mime, const char *id);
/* Starts the application with items (paths or addresses). dir can be NULL. False and the last error. */
bool lx_app_start(const LxApp *a, const char *const *items, int n, const char *dir);
/* Opens a path or an address with the default application, as a double-click does. */
bool lx_open(const char *item, const char *dir);
/* A program that runs apart from Conqueror. in_terminal: in a new terminal window. */
bool lx_start(char *const *argv, const char *dir, bool in_terminal);

#endif
