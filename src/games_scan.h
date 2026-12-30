/* games_scan.h: finds the installed games on a worker (docs/plans/m23-games.md). It reads files and the registry. It uses no network
 * and it starts no program. */
#ifndef CONQUEROR_GAMES_SCAN_H
#define CONQUEROR_GAMES_SCAN_H

#include "games.h"

/* Where the launchers keep their data. A list ends at the first NULL. All strings are malloc'd. */
#define GAMES_PLACES 8
typedef struct GamesPlaces {
    wchar_t *steam[GAMES_PLACES];      /* Steam folders (with steamapps) */
    wchar_t *epic;                     /* the folder of the .item files */
    wchar_t *gog_games;                /* a folder of GOG games, for tests; NULL: the registry */
    wchar_t *gog_galaxy;               /* the data folder of GOG Galaxy */
    wchar_t *gog_client;               /* GalaxyClient.exe */
    wchar_t *xbox_drives[32];          /* the roots of the drives */
    wchar_t *programs[3];              /* Program Files, whose parents are in games_scan.c */
    char    *choices;                  /* what the user chose (games_choice), or NULL */
    wchar_t *documents, *saved, *roaming, *local, *locallow;
} GamesPlaces;

void games_places_system(GamesPlaces *p);                          /* this PC and this user */
/* One folder with made-up data: Steam, Epic, GOG, Galaxy, Xbox (as the root of a drive) and User (Documents, Saved Games, AppData). */
void games_places_folder(GamesPlaces *p, const wchar_t *root);
void games_places_free(GamesPlaces *p);

/* The scan on this thread. cancel (may be NULL): stops when it is not 0. part (may be NULL): the list so far, after each source. */
GameList *games_scan(const GamesPlaces *p, volatile long *cancel, void (*part)(const GameList *l, void *user), void *user);

/* A drive, or a folder of the user that holds all kinds of files (Downloads, Desktop, Documents). */
bool games_shared_folder(const wchar_t *dir);

/* ---- the worker (UI thread calls) ---- */

/* Starts a scan if none runs. root: as games_places_folder, or NULL for this PC. choices: as games_choice, or NULL.
 * wake: called from the worker. */
void      games_start(const wchar_t *root, const char *choices, void (*wake)(void));
bool      games_running(void);
/* The newest list that the worker finished, once (the caller frees it with games_free), or NULL. */
GameList *games_take(void);
/* Stops the worker. Waits 2 s at most: a drive that does not answer cannot stop the end of Conqueror. */
void      games_quit(void);

#endif
