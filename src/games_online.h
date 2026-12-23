/* games_online.h: covers and details of games from the public store service of Steam (docs/plans/m23-games.md). No account and no key.
 *
 * It sends only the name of a game (search) or its Steam number (details and cover). It works on one thread, and it keeps each answer
 * in a cache folder, so a game is asked for once. With the setting off, it sends nothing and gives only what is in the cache.
 *
 * Cache folder (<state folder>\games):
 *   s-<hash of the plain name>.txt   "<app> <time>": the game of a name; app 0: no game has this name (asked again after 30 days)
 *   a-<app>.txt                      the details: name, developer, year and text, one line each
 *   a-<app>.jpg                      the cover, 600 x 900; a-<app>.none: the store has no cover (asked again after 30 days) */
#ifndef CONQUEROR_GAMES_ONLINE_H
#define CONQUEROR_GAMES_ONLINE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <wchar.h>

typedef struct GameHit { uint32_t app; char name[200]; } GameHit;           /* one result of a search */
typedef struct GameFacts {
    uint32_t app;
    char name[200], developer[200], about[1200];   /* UTF-8, "" when not known; about is one line */
    int  year;                                     /* 0 when not known */
} GameFacts;

/* ---- the rules (no network, no files) ---- */

/* Small ASCII letters and digits, and each byte of 128 or more. Without the signs for a trademark, a registered name and copyright.
 * "Tom's Game(tm) II" gives "tomsgameii". Returns the length. */
int  games_online_plain(const char *name, char *out, int cap);
/* The result with the same plain name, else the first one whose plain name is this name and an edition ("Definitive Edition",
 * "Game of the Year Edition", "GOTY", "Remastered", "Complete Edition", "Enhanced Edition", "Deluxe Edition", "Special Edition"), or
 * this name is that name with one of them. -1 when no result is sure. */
int  games_online_pick(const char *name, const GameHit *hits, int n);
bool games_online_search_url(const char *name, char *url, size_t cap);
bool games_online_item_url(uint32_t app, char *url, size_t cap);
/* The results of a search, up to max. Without soundtracks (the words "soundtrack" or "OST" in the name, but not in the search text) and items that are
 * not of the type "app". -1 for a text that is not a valid answer. */
int  games_online_read_search(const char *json, size_t len, const char *name, GameHit *out, int max);
/* The details and the address of the cover ("" when there is none). False for a text that is not a valid answer or for another item. */
bool games_online_read_item(const char *json, size_t len, uint32_t app, GameFacts *out, char *cover, size_t cap);

/* ---- the worker (UI thread calls) ---- */

/* folder: the cache folder; it is made when it is needed. wake: called from the thread after each new answer. */
void games_online_start(const wchar_t *folder, void (*wake)(void));
void games_online_quit(void);                     /* stops the thread; waits 2 s at most */
void games_online_set_enabled(bool on);

/* For each frame: what is known of a game, from memory. The first call queues the work: the cache first, then the network. app 0: the name finds
 * the game (games_online_pick). app not 0: this item of the store. key: the caller's name of the game; a different app or name for the
 * same key starts again. facts: also get the details (else only the cover). cover: a UTF-8 path or "".
 * False when nothing is known (yet). */
bool games_online_get(const char *key, const char *name, uint32_t app, bool facts, GameFacts *out, char *cover, size_t cap);

/* A search that the user started. It replaces the one before. */
void games_online_search(const char *text);
/* The results of the last search. *state: 0 no search, 1 it works, 2 it is done, 3 the store did not answer (or the setting is off). */
int  games_online_results(GameHit *out, int max, int *state);

#endif
