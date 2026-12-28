/* plat_openers.h: the apps that can open a file, and a start of one of them (see plat_base.h). Call both on the UI thread. */
#ifndef CONQUEROR_PLAT_OPENERS_H
#define CONQUEROR_PLAT_OPENERS_H

#include "plat_base.h"

typedef struct PlatOpener {
    char id[1024];            /* Windows: the program, or the name of a Store app. Linux: "org.videolan.VLC.desktop" */
    char name[128];
    char icon[1024];          /* a program or a PNG file with the icon, or "" */
} PlatOpener;

/* The apps for the type of path, the recommended ones first. Free the list with free(). */
int  plat_openers(const PlatChar *path, PlatOpener **out);
/* Opens the file with the app. An id that is the full path of a program also works when the system does not list it. The path of
 * a Store app changes with each update: then the app with the same name opens the file.
 * False: the app is not there any more, or it did not start. */
bool plat_opener_open(const char *id, const char *name, const PlatChar *path);

#endif
