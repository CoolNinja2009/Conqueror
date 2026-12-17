/* plat_paths.h: the system's known folders (see plat_base.h). */
#ifndef CONQUEROR_PLAT_PATHS_H
#define CONQUEROR_PLAT_PATHS_H

#include "plat_base.h"

typedef enum PlatKnownFolder {
    PLAT_FOLDER_DESKTOP, PLAT_FOLDER_DOWNLOADS, PLAT_FOLDER_DOCUMENTS, PLAT_FOLDER_PICTURES, PLAT_FOLDER_MUSIC,
    PLAT_FOLDER_VIDEOS,
    PLAT_FOLDER_LOCAL_APPDATA,      /* the user's data for this computer only (Windows: %LOCALAPPDATA%) */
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
