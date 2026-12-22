/* paths.c: the system's known folders on Windows (plat_paths.h). */
#include "win.h"
#include <shlobj.h>
#include <stdlib.h>
#include <string.h>

#include "../plat_paths.h"

/* ---- known folders ------------------------------------------------------------------------------------------- */

PlatChar *plat_known_folder(PlatKnownFolder folder, uint32_t flags) {
    static const GUID *const ids[] = {
        [PLAT_FOLDER_DESKTOP] = &FOLDERID_Desktop,           [PLAT_FOLDER_DOWNLOADS] = &FOLDERID_Downloads,
        [PLAT_FOLDER_DOCUMENTS] = &FOLDERID_Documents,       [PLAT_FOLDER_PICTURES] = &FOLDERID_Pictures,
        [PLAT_FOLDER_MUSIC] = &FOLDERID_Music,               [PLAT_FOLDER_VIDEOS] = &FOLDERID_Videos,
        [PLAT_FOLDER_LOCAL_APPDATA] = &FOLDERID_LocalAppData, [PLAT_FOLDER_CACHE] = &FOLDERID_LocalAppData, [PLAT_FOLDER_PROGRAM_FILES] = &FOLDERID_ProgramFiles,
        [PLAT_FOLDER_RECENT] = &FOLDERID_Recent,
    };
    if ((unsigned)folder >= sizeof ids / sizeof ids[0]) { SetLastError(ERROR_INVALID_PARAMETER); return NULL; }
    DWORD kf = 0;
    if (flags & PLAT_KNOWN_DEFAULT_PATH) kf |= KF_FLAG_DEFAULT_PATH;
    if (flags & PLAT_KNOWN_DONT_VERIFY) kf |= KF_FLAG_DONT_VERIFY;
    PWSTR path = NULL;
    wchar_t *out = NULL;
    if (SUCCEEDED(SHGetKnownFolderPath(ids[folder], kf, NULL, &path)) && path) out = _wcsdup(path);
    CoTaskMemFree(path);
    return out;
}

