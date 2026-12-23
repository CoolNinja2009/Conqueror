/* plat_apps.h: the applications that open a type, and the owner and permissions of an item (see plat_base.h). Only Linux
 * has this area. On Windows the shell shows "Open with" and Properties itself (plat_shell_menu.h). */
#ifndef CONQUEROR_PLAT_APPS_H
#define CONQUEROR_PLAT_APPS_H

#include "plat_base.h"

typedef struct PlatApp {
    char id[200];             /* "org.gnome.TextEditor.desktop" */
    char name[128];
} PlatApp;

/* The type of an item ("text/plain") and its description ("Plain text document", can be ""). */
bool plat_item_type(const PlatChar *path, char *mime, int mime_cap, char *text, int text_cap);
/* The applications for a type, the default first. all: then all the other applications by name. *main_count: how many are for
 * the type. Free the list with free(). It reads files, so call it on a worker or when the user asks for the list. */
int  plat_apps_for(const char *mime, bool all, PlatApp **out, int *main_count);
bool plat_app_open(const char *id, const PlatChar *const *paths, int count);
/* The names of all applications of the menu. It reads files, so call it on a worker. */
void plat_apps_names(void (*each)(void *user, const char *name), void *user);
/* Makes the application the default for the type, for this user only. */
bool plat_app_set_default(const char *mime, const char *id);

typedef struct PlatPerms {
    uint32_t mode;            /* the nine permission bits: 0400 is "the owner can read" */
    bool folder, link;
    bool own;                 /* this user can change the permissions */
    char owner[64], group[64];
    uint64_t created, accessed, modified;   /* file times. created is 0 when the file system does not keep it */
    uint64_t on_disk;
} PlatPerms;
/* The item itself. A link shows its own owner, and mode is then the mode of its target. */
bool plat_perms_get(const PlatChar *path, PlatPerms *out);
/* Changes the bits of mask to the values in mode. deep: also all items in the folder. A link in it stays as it is. For the
 * files in a folder an "execute" that the call turns on applies only to files that a user can execute already. */
bool plat_perms_set(const PlatChar *path, uint32_t mode, uint32_t mask, bool deep);

#endif
