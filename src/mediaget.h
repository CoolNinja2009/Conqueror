/* mediaget.h: gets ffmpeg and libmpv for an installed Conqueror (docs/plans/m33-small-setup.md, section 5).
 *
 * Each package has a folder with its name next to Conqueror.exe. The file package.txt in it has the SHA-256 of the package and the names of
 * its files. A package that is there causes no request. One worker does the work, and one process at a time: the others wait for its result.
 * Nothing is unpacked before the SHA-256 of the package is right. The old folder stays in use until the new one is complete.
 * The server gets only the version of Conqueror, in the User-Agent. */
#ifndef CONQUEROR_MEDIAGET_H
#define CONQUEROR_MEDIAGET_H

#include <stdbool.h>
#include <stdint.h>
#include <wchar.h>

#include "mediapack.h"

typedef enum MediaState {
    MEDIA_IDLE,                 /* not asked in this run */
    MEDIA_CHECKING,             /* also: another process does the work */
    MEDIA_LOADING,
    MEDIA_UNPACKING,
    MEDIA_READY,                /* all packages are there. The states from here on are the end of a run */
    MEDIA_METERED,              /* the connection costs money: only the user starts the download */
    MEDIA_IN_USE,               /* complete, but a program uses the old one: the next start changes them */
    MEDIA_NO_ANSWER,            /* no server answered, or the connection ended. The part stays */
    MEDIA_BAD_FILE,             /* not the right SHA-256. The download is gone */
    MEDIA_NO_SPACE,
    MEDIA_NO_RIGHTS,            /* this user cannot write next to Conqueror.exe */
    MEDIA_NOT_UNPACKED,         /* ConquerorArc did not run or a new file is gone, as after a virus scanner. The download stays */
} MediaState;

typedef struct MediaInfo {
    MediaState state;
    const char *name;           /* the package of this state, NULL for none */
    uint64_t done, total;       /* MEDIA_LOADING */
} MediaInfo;

typedef struct MediaConfig {
    const wchar_t *app;         /* the folder of Conqueror.exe */
    const wchar_t *folder;      /* where a download goes; the worker makes it */
    const char *agent;
    const MediaPackage *list;
    int count;                  /* at most 4 */
    bool (*metered)(void);      /* NULL: plat_http_metered */
    void (*wake)(void);         /* called on the worker after each change */
} MediaConfig;

void mediaget_init(const MediaConfig *c);
/* Checks the packages and gets what is missing. asked: the user wants it, also on a metered connection, and then it
 * reads all files that are there and replaces a damaged package. A call during a run does nothing. */
void mediaget_start(bool asked);
void mediaget_use_file(const wchar_t *path);     /* the same with a package that the user has */
void mediaget_get(MediaInfo *out);
bool mediaget_ended(MediaState s);               /* a run that ended with s */
void mediaget_quit(void);                        /* stops the worker */

/* Tests only: called on the worker after each step of a change (1 to 6). */
extern void (*mediaget_test_step)(int step);

#endif
