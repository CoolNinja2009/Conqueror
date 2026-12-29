/* games_play.h: counts the time of a game that Conqueror started (docs/plans/m23-games.md). A thread looks every 5 s for a program that runs
 * from the folder of the game, because a launcher starts the game in its own way. It ends when no program of the game runs. */
#ifndef CONQUEROR_GAMES_PLAY_H
#define CONQUEROR_GAMES_PLAY_H

#include <stdbool.h>
#include <stdint.h>
#include <wchar.h>

/* The game with this key started. exe: only this program counts, because dir has other programs too; NULL: each program of dir.
 * wake: called from the thread when games_play_take has something new. */
void games_play_start(const char *key, const wchar_t *dir, const wchar_t *exe, void (*wake)(void));
bool games_play_runs(const char *key);
/* The seconds that were counted since the last call, for one game after the other. False when there is nothing new. */
bool games_play_take(char *key, int cap, uint32_t *seconds);
void games_play_quit(void);
void games_play_every(uint32_t ms);   /* the time between two looks, before the first start. Only a test changes it */

#endif
