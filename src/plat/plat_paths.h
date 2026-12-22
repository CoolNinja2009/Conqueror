/* plat_paths.h: the system's known folders (see plat_base.h). */
#ifndef CONQUEROR_PLAT_PATHS_H
#define CONQUEROR_PLAT_PATHS_H

#include "plat_base.h"

/* The name of Conqueror's own folder in PLAT_FOLDER_LOCAL_APPDATA and PLAT_FOLDER_CACHE. */
#ifdef _WIN32
#define PLAT_APP_FOLDER L"Conqueror"
#else
#define PLAT_APP_FOLDER L"conqueror"
#endif

typedef enum PlatKnownFolder {
    PLAT_FOLDER_DESKTOP, PLAT_FOLDER_DOWNLOADS, PLAT_FOLDER_DOCUMENTS, PLAT_FOLDER_PICTURES, PLAT_FOLDER_MUSIC,
    PLAT_FOLDER_VIDEOS,
    PLAT_FOLDER_LOCAL_APPDATA,      /* the user's data for this computer only (Windows: %LOCALAPPDATA%, Linux: $XDG_STATE_HOME) */
    PLAT_FOLDER_CACHE,              /* data that Conqueror can make again (Windows: %LOCALAPPDATA%, Linux: $XDG_CACHE_HOME) */
    PLAT_FOLDER_PROGRAM_FILES, PLAT_FOLDER_RECENT
} PlatKnownFolder;
enum {
    PLAT_KNOWN_DEFAULT_PATH = 1,   /* the folder's default place, not where the user moved it */
    PLAT_KNOWN_DONT_VERIFY  = 2,   /* do not check that the folder exists */
};
/* The path of a known folder, without a separator at the end, in a new string (free with free()). NULL when the
 * system does not have it. */
PlatChar *plat_known_folder(PlatKnownFolder folder, uint32_t flags);

#endif
