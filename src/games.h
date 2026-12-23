/* games.h: the installed games of the launchers (docs/plans/m23-games.md). No Bare and no Win32.
 *
 * This file has the list, its order and its totals, and the parsers for the files of the launchers. The parsers read text in
 * memory. They return false for text that is damaged or that is not a game, and they never fail in a different way.
 * games_scan.h reads the disk and the registry on a worker. */
#ifndef CONQUEROR_GAMES_H
#define CONQUEROR_GAMES_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <wchar.h>

typedef enum GameStore { GAME_STEAM, GAME_EPIC, GAME_GOG, GAME_XBOX, GAME_FOLDER, GAME_STORES } GameStore;   /* GAME_FOLDER: a folder with a program, no launcher */
const char *games_store_name(GameStore s);   /* "Steam", "Epic Games", "GOG", "Xbox", "Game folder" */

typedef struct Game {
    GameStore store;
    char    *id;              /* the id of the launcher; unique in one store */
    char    *name;
    wchar_t *dir;             /* the folder of the game */
    wchar_t  drive[260];      /* the root of its drive ("D:\") */
    bool     offline;         /* the drive is not connected */
    bool     manual;          /* the user added its program (kind '!' of games_choice) */
    uint32_t app;             /* its number in the Steam store, 0 when not known */
    uint32_t minutes;         /* the play time that the launcher saves (Steam, GOG), 0 when not known */
    bool     own_picture;     /* the user chose picture */
    bool     loose;           /* found in a folder, not in the data of a launcher (also a copied GOG folder) */
    uint64_t size;            /* bytes, when size_known */
    bool     size_known;      /* false: the launcher saves no size (sizes.h has it, with the two keys below) */
    uint32_t volume;          /* the volume and the file id of dir, for sizes.h; 0 when not read */
    uint64_t file_id;
    uint64_t played;          /* the last play as a file time, 0 when not known */
    char    *picture;         /* a cover or a logo (UTF-8 path), or NULL */
    wchar_t *exe;             /* the program, for its icon, or NULL */
    wchar_t *mods, *saves;    /* folders that exist, or NULL */
    wchar_t *play, *play_args;       /* what Play opens (an address or a program), or NULL */
    wchar_t *remove;                 /* what Uninstall opens, or NULL */
} Game;

typedef struct GameList { Game *v; int n, cap; } GameList;

void  games_free_one(Game *g);                          /* the strings of g */
void  games_free(GameList *l);                          /* also the list itself (malloc) */
/* Adds *g and takes its strings, also when it fails. A game with the same store and id is not added twice. */
bool  games_add(GameList *l, Game *g);
GameList *games_copy(const GameList *l);                /* a deep copy, or NULL */
int   games_find(const GameList *l, GameStore store, const char *id);   /* -1 when it is not there */

/* ---- the order and the totals ---- */

typedef enum GameSort { GAME_SORT_SIZE, GAME_SORT_NAME, GAME_SORT_PLAYED, GAME_SORT_TIME, GAME_SORTS } GameSort;
/* The indexes of the games in this order in out (room for l->n). Size and last play: the largest first. An unknown value is last, and
 * equal values are in the order of the names. filter: words that all must be in the name or in the name of the launcher ("" or NULL: all).
 * drive: only this drive (NULL or "": all). */
int   games_order(const GameList *l, GameSort sort, const char *filter, const wchar_t *drive, int *out);

typedef struct GameDrive { wchar_t root[260]; int count, unknown; uint64_t bytes; bool offline; } GameDrive;
/* The drives in the order of their roots, with the sum of the sizes. unknown: the games whose size is not known. */
int   games_drives(const GameList *l, GameDrive *out, int max);

/* The games for Home: the ones played last, or the largest when no game has a time (*by_played tells which). Games on a drive
 * that is not connected are not in it. Returns how many (max at most). */
int   games_home(const GameList *l, int *out, int max, bool *by_played);

/* ---- Steam (VDF text) ---- */

/* Calls fn for each library folder of libraryfolders.vdf (old and new form). False when the text is damaged. */
bool  steam_libraries(const char *text, size_t len, void (*fn)(const char *path, void *user), void *user);

typedef struct SteamApp { char id[16]; char name[256]; char dir[260]; uint64_t size, played; } SteamApp;
/* appmanifest_<id>.acf. False when it is damaged, not fully installed, or a tool (Proton, a runtime). played: a file time. */
bool  steam_manifest(const char *text, size_t len, SteamApp *out);

/* Calls fn for each app with a time in localconfig.vdf. played: the last play as a file time, minutes: the play time (0: not known). False when the text is damaged. */
bool  steam_played(const char *text, size_t len, void (*fn)(const char *id, uint64_t played, uint32_t minutes, void *user), void *user);

/* ---- Epic Games (.item, JSON) ---- */

typedef struct EpicApp { char id[128]; char name[256]; char dir[1024]; char exe[512]; char link[512]; uint64_t size; } EpicApp;
/* link: the address that starts the game. False when it is damaged, incomplete, an add-on or not a game. */
bool  epic_manifest(const char *text, size_t len, EpicApp *out);

/* ---- GOG (goggame-<id>.info, JSON) ---- */

typedef struct GogApp { char id[32]; char name[256]; char exe[512]; bool addon; } GogApp;
/* exe: the main program, relative to the folder of the game, or "". False when it is damaged or an add-on (addon is then true). */
bool  gog_info(const char *text, size_t len, GogApp *out);

/* ---- Xbox ---- */

/* .GamingRoot of a drive: the games folder, relative to the root of the drive. False when it is damaged. */
bool  xbox_gaming_root(const void *data, size_t len, char *out, int cap);

typedef struct XboxApp { char package[128]; char name[256]; char family[160]; char app[64]; char logo[260]; } XboxApp;
/* MicrosoftGame.config (XML). name is "" when it is a name of a resource. family is the package family name, app the id of the
 * program in the package ("" when not there). False when it is damaged. */
bool  xbox_config(const char *text, size_t len, XboxApp *out);
/* "<name>_<hash of the publisher>": the package family name that Windows makes. */
bool  xbox_family(const char *name, const char *publisher, char *out, int cap);

/* ---- mods and saved games ---- */

/* The folders that a game uses. An empty text: the base is not known. */
typedef struct GameBases {
    const wchar_t *game, *documents, *saved, *roaming, *local, *locallow;
} GameBases;
/* The folder of the mods and of the saved games, when the result is sure (docs/plans/m23-games.md). exists: true for a folder. */
bool  games_mods_dir(const char *name, const GameBases *b, bool (*exists)(const wchar_t *dir), wchar_t *out, int cap);
bool  games_saves_dir(const char *name, const GameBases *b, bool (*exists)(const wchar_t *dir), wchar_t *out, int cap);

/* ---- a folder with a program ---- */

/* How well a program fits as the game of this folder: higher is better, -1 never (an uninstaller, a redistributable, a crash reporter).
 * file: its name. unity: the folder "<name>_Data" is next to it. */
int   games_program_score(const char *file, uint64_t size, const char *folder, bool unity);
/* A folder that belongs to one game ("bin", "Win64", "Engine"), so it is not a game by itself. */
bool  games_part_folder(const char *name);
/* A folder without a game: a redistributable, or the launcher itself. */
bool  games_skip_folder(const char *name);
/* The name of a game from the name of its folder: "Stone.Path.v1.2-GRP" gives "Stone Path". */
void  games_title(const char *folder, char *out, int cap);

/* What the user chose, as text with one line for each path: "+<folder>" is added, "-<folder>" is removed from the list, and
 * "=<folder>\t<program>" has a different program. "!<program>\t<name>" is a game that the user added. For the key of a game (games_key):
 * "#<key>\t<name>", "@<key>\t<picture>" and "$<key>\t<number in the Steam store>". Looks for path (not case-sensitive on Windows). Returns the text after the path
 * ("" when there is none, up to the end of the line), or NULL. */
const char *games_choice(const char *choices, char kind, const char *path);
/* A copy of choices without the lines of this kind for path, and with a new line when add is true (malloc). */
char *games_choose(const char *choices, char kind, const char *path, const char *program, bool add);

/* The key of a game in the choices: its program for a game that the user added, else its folder. */
void  games_key(const Game *g, char *out, int cap);
/* The play time: "35 minutes", "1 hour", "42 hours". "" for 0. */
void  games_time_text(char *out, int cap, uint32_t minutes);

/* A time in seconds since 1970 as a file time. 0 stays 0. */
uint64_t games_time(int64_t unix_seconds);
/* The text of the last play from now: "Today", "Yesterday", "5 days ago" or a date. "" for 0. */
void  games_played_text(char *out, int cap, uint64_t played, uint64_t now);

#endif
