/* link.c: shortcut files (plat_link.h), through the shell's IShellLink. */
#include "win.h"

#include <shlobj.h>

#include "../plat_link.h"

uint32_t plat_link_create(const PlatChar *lnk, const PlatChar *target) {
    if (!lnk || !target || !lnk[0] || !target[0]) return ERROR_INVALID_PARAMETER;
    HRESULT init = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);   /* S_FALSE or RPC_E_CHANGED_MODE: COM is on */
    IShellLinkW *link = NULL;
    IPersistFile *file = NULL;
    HRESULT hr = CoCreateInstance(&CLSID_ShellLink, NULL, CLSCTX_INPROC_SERVER, &IID_IShellLinkW, (void **)&link);
    if (SUCCEEDED(hr)) hr = link->lpVtbl->SetPath(link, target);
    if (SUCCEEDED(hr)) {
        /* the folder of the target is where the program starts, as Explorer's own shortcuts do */
        wchar_t dir[MAX_PATH * 4];
        wcsncpy(dir, target, ARRAYSIZE(dir) - 1);
        dir[ARRAYSIZE(dir) - 1] = 0;
        wchar_t *slash = wcsrchr(dir, L'\\');
        if (slash && slash > dir && !(slash[-1] == L':' && !slash[1])) {   /* a drive root itself has none */
            if (slash[-1] == L':') slash[1] = 0;   /* "E:\": the backslash stays */
            else *slash = 0;
            link->lpVtbl->SetWorkingDirectory(link, dir);
        }
    }
    if (SUCCEEDED(hr)) hr = link->lpVtbl->QueryInterface(link, &IID_IPersistFile, (void **)&file);
    if (SUCCEEDED(hr)) hr = file->lpVtbl->Save(file, lnk, TRUE);
    if (file) file->lpVtbl->Release(file);
    if (link) link->lpVtbl->Release(link);
    if (init == S_OK || init == S_FALSE) CoUninitialize();
    if (SUCCEEDED(hr)) return 0;
    return HRESULT_FACILITY(hr) == FACILITY_WIN32 ? (uint32_t)HRESULT_CODE(hr) : (uint32_t)hr;
}

uint32_t plat_link_hard(const PlatChar *name, const PlatChar *existing) {
    return CreateHardLinkW(name, existing, NULL) ? 0 : GetLastError();
}
