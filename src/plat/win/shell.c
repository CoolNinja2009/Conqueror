/* shell.c: the system shell on Windows (plat_shell.h). */
#define COBJMACROS
#include "win.h"

#include <shellapi.h>
#include <shlwapi.h>
#include <shlobj.h>
#include <commctrl.h>
#include <stdlib.h>
#include <string.h>

#include "../plat_shell.h"

#ifndef SHIL_EXTRALARGE
#define SHIL_EXTRALARGE 2
#endif
#ifndef SHIL_JUMBO
#define SHIL_JUMBO 4
#endif

static wchar_t *dup_w(const wchar_t *w) {
    size_t n = wcslen(w) + 1;
    wchar_t *d = malloc(n * sizeof *d);
    if (d) memcpy(d, w, n * sizeof *d);
    return d;
}

/* ---- icons and type names ------------------------------------------------------------------------------------ */

static const GUID iid_image_list = { 0x46EB5926, 0x582E, 0x4017, { 0x9F, 0xDF, 0xE8, 0x99, 0x8D, 0xAA, 0x09, 0x50 } };
static HIMAGELIST list48, list256;

void plat_shell_icons_init(void) {
    void *l = NULL;
    if (SUCCEEDED(SHGetImageList(SHIL_EXTRALARGE, &iid_image_list, &l))) list48 = (HIMAGELIST)l;
    l = NULL;
    if (SUCCEEDED(SHGetImageList(SHIL_JUMBO, &iid_image_list, &l))) list256 = (HIMAGELIST)l;
}

int plat_shell_type_info(const PlatChar *name, bool folder, PlatChar *type_name, int cap) {
    SHFILEINFOW fi;
    memset(&fi, 0, sizeof fi);
    int index = -1;
    if (SHGetFileInfoW(name, folder ? FILE_ATTRIBUTE_DIRECTORY : FILE_ATTRIBUTE_NORMAL, &fi, sizeof fi,
                       SHGFI_USEFILEATTRIBUTES | SHGFI_SYSICONINDEX | SHGFI_TYPENAME))
        index = fi.iIcon;
    if (type_name && cap > 0) {
        wcsncpy(type_name, fi.szTypeName, (size_t)cap - 1);
        type_name[cap - 1] = 0;
    }
    return index;
}

bool plat_shell_item(const PlatChar *path, PlatChar *name, int cap, int *icon) {
    SHFILEINFOW fi;
    memset(&fi, 0, sizeof fi);
    UINT flags = (name ? SHGFI_DISPLAYNAME : 0) | (icon ? SHGFI_SYSICONINDEX : 0);
    bool ok = SHGetFileInfoW(path, 0, &fi, sizeof fi, flags) != 0;
    if (name && cap > 0) {
        wcsncpy(name, ok ? fi.szDisplayName : L"", (size_t)cap - 1);
        name[cap - 1] = 0;
    }
    if (icon && ok) *icon = fi.iIcon;
    return ok;
}

/* Draws an icon, draw x draw pixels at (at, at), into a size x size 32-bit DIB and turns it into
 * straight-alpha RGBA. *extent: how far right or down the icon's pixels reach (to spot small icons
 * that Windows left in the corner of a jumbo one). */
static unsigned char *icon_pixels(HICON icon, int size, int at, int draw, int *extent) {
    if (extent) *extent = 0;
    if (!icon) return NULL;
    BITMAPINFO bi = { 0 };
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = size;
    bi.bmiHeader.biHeight = -size;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    void *bits = NULL;
    HDC dc = CreateCompatibleDC(NULL);
    HBITMAP bmp = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, NULL, 0);
    if (!bmp || !bits) { DeleteDC(dc); return NULL; }
    HGDIOBJ old = SelectObject(dc, bmp);
    memset(bits, 0, (size_t)size * size * 4);
    DrawIconEx(dc, at, at, icon, draw, draw, 0, NULL, DI_NORMAL);
    GdiFlush();
    unsigned char *p = bits;
    int n = size * size;
    bool alpha = false;
    for (int i = 0; i < n && !alpha; i++) alpha = p[i * 4 + 3] != 0;
    unsigned char *rgba = malloc((size_t)n * 4);
    if (rgba) {
        int bottom = -1, right = -1;   /* trim nothing, but find whether the icon is all blank */
        for (int i = 0; i < n; i++) {
            unsigned b = p[i * 4], g = p[i * 4 + 1], r = p[i * 4 + 2], a = p[i * 4 + 3];
            if (!alpha) a = (r | g | b) ? 255 : 0;   /* old icons without alpha */
            if (a > 0 && a < 255) {   /* premultiplied -> straight */
                r = r * 255 / a; g = g * 255 / a; b = b * 255 / a;
                if (r > 255) r = 255;
                if (g > 255) g = 255;
                if (b > 255) b = 255;
            }
            rgba[i * 4] = (unsigned char)r;
            rgba[i * 4 + 1] = (unsigned char)g;
            rgba[i * 4 + 2] = (unsigned char)b;
            rgba[i * 4 + 3] = (unsigned char)a;
            if (a) {
                int y = i / size, x = i % size;
                if (y > bottom) bottom = y;
                if (x > right) right = x;
            }
        }
        if (extent) *extent = (bottom > right ? bottom : right) + 1;
        if (bottom < 0) { free(rgba); rgba = NULL; }   /* all blank */
    }
    SelectObject(dc, old);
    DeleteObject(bmp);
    DeleteDC(dc);
    return rgba;
}

unsigned char *plat_shell_icon_pixels(int index, bool big) {
    HIMAGELIST l = big ? list256 : list48;
    if (!l || index < 0) return NULL;
    HICON icon = ImageList_GetIcon(l, index, ILD_TRANSPARENT);
    int extent = 0;
    unsigned char *px = icon_pixels(icon, big ? 256 : 48, 0, big ? 256 : 48, &extent);
    if (icon) DestroyIcon(icon);
    if (big && px && extent <= 64 && list48) {
        /* A type with no large art: Windows puts its small icon in the jumbo slot's corner. Centre
         * the 48 px one instead, at half the tile, the way Explorer frames it. */
        free(px);
        icon = ImageList_GetIcon(list48, index, ILD_TRANSPARENT);
        px = icon_pixels(icon, 256, 64, 128, NULL);
        if (icon) DestroyIcon(icon);
    }
    return px;
}

/* ---- the icon libraries of Windows ---------------------------------------------------------------------------- */

static bool library_path(int lib, wchar_t *out, int cap) {
    static const wchar_t *const names[PLAT_ICON_LIBS] = { L"imageres.dll", L"shell32.dll" };
    wchar_t dir[MAX_PATH];
    UINT n = GetSystemDirectoryW(dir, MAX_PATH);
    if (lib < 0 || lib >= PLAT_ICON_LIBS || !n || n >= MAX_PATH) return false;
    int k = _snwprintf(out, (size_t)cap, L"%ls\\%ls", dir, names[lib]);
    return k > 0 && k < cap;
}

typedef struct IconIds { int *ids, n, cap; } IconIds;

static BOOL CALLBACK icon_id(HMODULE m, LPCWSTR type, LPWSTR name, LONG_PTR ctx) {
    (void)m;
    (void)type;
    IconIds *v = (IconIds *)ctx;
    if (IS_INTRESOURCE(name) && v->n < v->cap) v->ids[v->n++] = (int)(ULONG_PTR)name;
    return v->n < v->cap;
}

int plat_shell_library_icons(int lib, int *ids, int cap) {
    wchar_t path[MAX_PATH + 16];
    if (!library_path(lib, path, ARRAYSIZE(path))) return 0;
    HMODULE m = LoadLibraryExW(path, NULL, LOAD_LIBRARY_AS_DATAFILE | LOAD_LIBRARY_AS_IMAGE_RESOURCE);
    if (!m) return 0;
    IconIds v = { ids, 0, cap };
    EnumResourceNamesW(m, (LPCWSTR)RT_GROUP_ICON, icon_id, (LONG_PTR)&v);
    FreeLibrary(m);
    return v.n;
}

unsigned char *plat_shell_library_icon(int lib, int id, int px) {
    wchar_t path[MAX_PATH + 16];
    HICON icon = NULL;
    if (id <= 0 || px <= 0 || px > 256 || !library_path(lib, path, ARRAYSIZE(path))) return NULL;
    if (SHDefExtractIconW(path, -id, 0, &icon, NULL, (UINT)px) != S_OK || !icon) return NULL;
    unsigned char *rgba = icon_pixels(icon, px, 0, px, NULL);
    DestroyIcon(icon);
    return rgba;
}

/* ---- shortcuts --------------------------------------------------------------------------------------------- */

bool plat_shell_link_target(const PlatChar *lnk, PlatChar *out, int cap) {
    IShellLinkW *sl = NULL;
    IPersistFile *pf = NULL;
    bool ok = false;
    out[0] = 0;
    if (FAILED(CoCreateInstance(&CLSID_ShellLink, NULL, CLSCTX_INPROC_SERVER, &IID_IShellLinkW, (void **)&sl)))
        return false;
    if (SUCCEEDED(IShellLinkW_QueryInterface(sl, &IID_IPersistFile, (void **)&pf)) &&
        SUCCEEDED(IPersistFile_Load(pf, lnk, STGM_READ)) &&
        SUCCEEDED(IShellLinkW_GetPath(sl, out, cap, NULL, SLGP_RAWPATH)) && out[0])
        ok = true;
    if (pf) IPersistFile_Release(pf);
    IShellLinkW_Release(sl);
    return ok;
}

/* ---- file dialogs ------------------------------------------------------------------------------------------ */

bool plat_shell_matches(const wchar_t *name, const wchar_t *pattern) {
    return PathMatchSpecW(name, pattern) != FALSE;
}

bool plat_shell_ext_known(const wchar_t *ext) {
    HKEY h;
    if (!ext || ext[0] != L'.' || !ext[1] || wcschr(ext, L'\\') || RegOpenKeyExW(HKEY_CLASSES_ROOT, ext, 0, KEY_READ, &h) != ERROR_SUCCESS)
        return false;
    RegCloseKey(h);
    return true;
}

bool plat_shell_result(const char *utf8) {
    HANDLE h = GetStdHandle(STD_OUTPUT_HANDLE);
    DWORD len = (DWORD)strlen(utf8), put;
    return WriteFile(h, utf8, len, &put, NULL) && put == len && WriteFile(h, "\n", 1, &put, NULL) && put == 1;
}

/* Keep the owner painting while the picker is up. Drain as it writes, even for selections
 * larger than the pipe buffer. Only a successful process exit commits a reply. */
int plat_shell_dialog_wait(PlatProc *child, PlatFile *pipe, char **data) {
    HWND owner = GetActiveWindow();
    bool disable = owner && IsWindowEnabled(owner);
    if (disable) EnableWindow(owner, FALSE);
    size_t used = 0, cap = 0;
    bool finished = false, failed = false;
    DWORD code = 2;
    for (;;) {
        DWORD available = 0;
        if (PeekNamedPipe(pipe->h, NULL, 0, NULL, &available, NULL) && available) {
            char block[8192];
            DWORD got;
            if (!ReadFile(pipe->h, block, available < sizeof block ? available : (DWORD)sizeof block, &got, NULL) || !got) break;
            if (failed) continue;
            if (used + got + 1 > cap) {
                cap = (used + got + 1) * 2;
                char *next = realloc(*data, cap);
                if (!next) { failed = true; continue; }
                *data = next;
            }
            memcpy(*data + used, block, got);
            used += got;
            (*data)[used] = 0;
            continue;
        }
        if (finished) { GetExitCodeProcess(child->h, &code); break; }
        DWORD r = MsgWaitForMultipleObjects(1, &child->h, FALSE, 50, QS_ALLINPUT);
        if (r == WAIT_FAILED) break;
        if (r == WAIT_OBJECT_0) finished = true;
        if (r == WAIT_OBJECT_0 + 1) {
            MSG msg;
            while (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE)) {
                if (msg.message == WM_QUIT) { PostQuitMessage((int)msg.wParam); goto end; }
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            }
        }
    }
end:
    if (disable) { EnableWindow(owner, TRUE); SetActiveWindow(owner); }
    return failed || code > 1 ? -1 : (int)code;
}

bool plat_shell_pick(const PlatChar *initial, bool folders_only, const PlatChar *title, const PlatFileType *types,
                     int type_count, PlatChar *path, int cap) {
    COMDLG_FILTERSPEC specs[16];
    if (type_count > 16) type_count = 16;
    for (int i = 0; types && i < type_count; i++) {
        specs[i].pszName = types[i].name;
        specs[i].pszSpec = types[i].pattern;
    }
    IFileOpenDialog *dialog = NULL;
    if (FAILED(CoCreateInstance(&CLSID_FileOpenDialog, NULL, CLSCTX_INPROC_SERVER, &IID_IFileOpenDialog,
                                (void **)&dialog))) return false;
    FILEOPENDIALOGOPTIONS options;
    HRESULT hr = IFileOpenDialog_GetOptions(dialog, &options);
    if (SUCCEEDED(hr)) hr = IFileOpenDialog_SetOptions(dialog, options | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST |
                                                       (folders_only ? FOS_PICKFOLDERS : FOS_FILEMUSTEXIST));
    if (SUCCEEDED(hr) && !folders_only) {
        if (types && type_count > 0) IFileOpenDialog_SetFileTypes(dialog, (UINT)type_count, specs);
        if (title) IFileOpenDialog_SetTitle(dialog, title);
    }
    if (SUCCEEDED(hr) && initial && initial[0]) {
        IShellItem *folder = NULL;
        if (SUCCEEDED(SHCreateItemFromParsingName(initial, NULL, &IID_IShellItem, (void **)&folder))) {
            IFileOpenDialog_SetFolder(dialog, folder);
            IShellItem_Release(folder);
        }
    }
    if (SUCCEEDED(hr)) hr = IFileOpenDialog_Show(dialog, GetActiveWindow());
    IShellItem *picked = NULL;
    if (SUCCEEDED(hr)) hr = IFileOpenDialog_GetResult(dialog, &picked);
    PWSTR name = NULL;
    if (SUCCEEDED(hr)) hr = IShellItem_GetDisplayName(picked, SIGDN_FILESYSPATH, &name);
    bool ok = SUCCEEDED(hr) && name && (int)wcslen(name) < cap;
    if (ok) wcscpy(path, name);
    CoTaskMemFree(name);
    if (picked) IShellItem_Release(picked);
    IFileOpenDialog_Release(dialog);
    return ok;
}

int plat_shell_pick_files(const PlatChar *initial, const PlatChar *title, PlatChar ***out) {
    *out = NULL;
    IFileOpenDialog *dialog = NULL;
    if (FAILED(CoCreateInstance(&CLSID_FileOpenDialog, NULL, CLSCTX_INPROC_SERVER, &IID_IFileOpenDialog,
                                (void **)&dialog))) return 0;
    FILEOPENDIALOGOPTIONS options;
    HRESULT hr = IFileOpenDialog_GetOptions(dialog, &options);
    if (SUCCEEDED(hr)) hr = IFileOpenDialog_SetOptions(dialog, options | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST |
                                                       FOS_FILEMUSTEXIST | FOS_ALLOWMULTISELECT);
    if (SUCCEEDED(hr) && title) IFileOpenDialog_SetTitle(dialog, title);
    if (SUCCEEDED(hr) && initial && initial[0]) {
        IShellItem *folder = NULL;
        if (SUCCEEDED(SHCreateItemFromParsingName(initial, NULL, &IID_IShellItem, (void **)&folder))) {
            IFileOpenDialog_SetFolder(dialog, folder);
            IShellItem_Release(folder);
        }
    }
    if (SUCCEEDED(hr)) hr = IFileOpenDialog_Show(dialog, GetActiveWindow());
    IShellItemArray *items = NULL;
    if (SUCCEEDED(hr)) hr = IFileOpenDialog_GetResults(dialog, &items);
    DWORD n = 0;
    if (SUCCEEDED(hr)) hr = IShellItemArray_GetCount(items, &n);
    int got = 0;
    wchar_t **list = SUCCEEDED(hr) && n ? calloc(n, sizeof *list) : NULL;
    for (DWORD i = 0; list && i < n; i++) {
        IShellItem *it = NULL;
        PWSTR name = NULL;
        if (SUCCEEDED(IShellItemArray_GetItemAt(items, i, &it)) &&
            SUCCEEDED(IShellItem_GetDisplayName(it, SIGDN_FILESYSPATH, &name)) && name)
            if ((list[got] = dup_w(name)) != NULL) got++;
        CoTaskMemFree(name);
        if (it) IShellItem_Release(it);
    }
    if (items) IShellItemArray_Release(items);
    IFileOpenDialog_Release(dialog);
    if (!got) { free(list); return 0; }
    *out = list;
    return got;
}

/* ---- programs ---------------------------------------------------------------------------------------------- */

bool plat_shell_is_program(const PlatChar *path) {
    DWORD type;
    return GetBinaryTypeW(path, &type) != 0;
}

bool plat_shell_run(const PlatChar *program, const PlatChar *args, const PlatChar *dir) {
    SHELLEXECUTEINFOW sei = { sizeof sei };
    sei.fMask = SEE_MASK_NOASYNC | SEE_MASK_FLAG_NO_UI;
    sei.lpVerb = L"open";
    sei.lpFile = program;
    sei.lpParameters = args;
    sei.lpDirectory = dir;
    sei.nShow = SW_SHOWNORMAL;
    return ShellExecuteExW(&sei) != 0;
}

/* ---- system settings and the clipboard ------------------------------------------------------------------- */

bool plat_shell_animations(void) {
    BOOL on = TRUE;
    SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &on, 0);
    return on != FALSE;
}

bool plat_shell_clip_text(const PlatChar *text) {
    if (plat_test_run()) return clip_private_text(text);
    size_t chars = wcslen(text) + 1;
    HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, chars * sizeof(wchar_t));
    if (!mem) return false;
    wchar_t *w = GlobalLock(mem);
    memcpy(w, text, chars * sizeof(wchar_t));
    GlobalUnlock(mem);
    bool open = false;
    for (int tries = 0; tries < 10 && !(open = OpenClipboard(NULL) != 0); tries++) Sleep(10);   /* another program may hold it for a moment */
    if (open) {
        EmptyClipboard();
        bool ok = SetClipboardData(CF_UNICODETEXT, mem) != NULL;
        if (!ok) GlobalFree(mem);
        CloseClipboard();
        return ok;
    }
    GlobalFree(mem);
    return false;
}

const void *plat_shell_app_data(int id, int *size) {
    HRSRC r = FindResourceW(NULL, MAKEINTRESOURCEW(id), MAKEINTRESOURCEW(10) /* RT_RCDATA */);
    HGLOBAL g = r ? LoadResource(NULL, r) : NULL;
    const void *bytes = g ? LockResource(g) : NULL;
    if (size) *size = bytes ? (int)SizeofResource(NULL, r) : 0;
    return bytes;
}

/* ---- the window's icon -------------------------------------------------------------------------------------- */

static BOOL CALLBACK main_window(HWND w, LPARAM out) {
    if (!IsWindowVisible(w) || GetWindow(w, GW_OWNER)) return TRUE;
    *(HWND *)out = w;
    return FALSE;
}

bool plat_shell_window_icon(int id) {
    HWND w = NULL;
    EnumThreadWindows(GetCurrentThreadId(), main_window, (LPARAM)&w);
    if (!w) return false;
    /* LoadImageW picks the nearest size in the icon group for the window's DPI. Keep each icon: the window
     * uses it until another WM_SETICON, and the next call can need it again. */
    static HICON lg_icon[8], sm_icon[8];
    static UINT lg_dpi[8], sm_dpi[8];
    if (id < 1 || id >= 8) return false;
    UINT dpi = GetDpiForWindow(w);
    if (!dpi) dpi = 96;
    HINSTANCE inst = GetModuleHandleW(NULL);
    if (!lg_icon[id] || lg_dpi[id] != dpi) {
        int s = GetSystemMetricsForDpi(SM_CXICON, dpi);
        HICON h = (HICON)LoadImageW(inst, MAKEINTRESOURCEW(id), IMAGE_ICON, s, s, LR_DEFAULTCOLOR);
        if (!h) return false;
        lg_icon[id] = h;   /* an older one of another DPI stays: the window can still hold it */
        lg_dpi[id] = dpi;
    }
    if (!sm_icon[id] || sm_dpi[id] != dpi) {
        int s = GetSystemMetricsForDpi(SM_CXSMICON, dpi);
        HICON h = (HICON)LoadImageW(inst, MAKEINTRESOURCEW(id), IMAGE_ICON, s, s, LR_DEFAULTCOLOR);
        if (!h) return false;
        sm_icon[id] = h;
        sm_dpi[id] = dpi;
    }
    SendMessageW(w, WM_SETICON, ICON_BIG, (LPARAM)lg_icon[id]);
    SendMessageW(w, WM_SETICON, ICON_SMALL, (LPARAM)sm_icon[id]);
    return true;
}
