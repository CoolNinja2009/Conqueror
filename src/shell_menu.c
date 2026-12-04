/* shell_menu.c: the Windows shell's own context menu ("Show more options"), and its verbs run directly
 * (Properties, Open with).
 *
 * The menu comes from the items' parent folder (IShellFolder::GetUIObjectOf) or, for the empty space of a
 * folder, from the folder's view object. While it is open the window is subclassed, so the submenus that
 * shell extensions fill in late (Open with, Send to, New) get the messages they need (IContextMenu2/3).
 * Rename is ours: the shell's rename needs an Explorer view, so that verb comes back to the caller. */
#define COBJMACROS
#include "app.h"

#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <commctrl.h>
#include <string.h>

#define CMD_FIRST 1
#define CMD_LAST 0x7FFF

static IContextMenu2 *menu2;
static IContextMenu3 *menu3;

static LRESULT CALLBACK forward(HWND w, UINT m, WPARAM wp, LPARAM lp, UINT_PTR id, DWORD_PTR data) {
    (void)id; (void)data;
    switch (m) {
    case WM_INITMENUPOPUP: case WM_DRAWITEM: case WM_MEASUREITEM: case WM_MENUCHAR: {
        LRESULT r = 0;
        if (menu3 && SUCCEEDED(IContextMenu3_HandleMenuMsg2(menu3, m, wp, lp, &r))) return m == WM_MENUCHAR ? r : 0;
        if (menu2 && SUCCEEDED(IContextMenu2_HandleMenuMsg(menu2, m, wp, lp))) return 0;
        break;
    }
    default: break;
    }
    return DefSubclassProc(w, m, wp, lp);
}

/* The items' context menu. All must share one folder; NULL if they can't be found. */
static IContextMenu *items_menu(HWND hwnd, const wchar_t *const *paths, int count) {
    if (count <= 0 || count > 512) return NULL;
    PIDLIST_ABSOLUTE *abs = calloc((size_t)count, sizeof *abs);
    PCUITEMID_CHILD *kids = calloc((size_t)count, sizeof *kids);
    IShellFolder *parent = NULL;
    IContextMenu *cm = NULL;
    int n = 0;
    if (!abs || !kids) goto done;
    for (int i = 0; i < count; i++) {
        if (FAILED(SHParseDisplayName(paths[i], NULL, &abs[i], 0, NULL))) goto done;
        n = i + 1;
    }
    if (FAILED(SHBindToParent(abs[0], &IID_IShellFolder, (void **)&parent, &kids[0]))) goto done;
    for (int i = 1; i < count; i++) kids[i] = ILFindLastID(abs[i]);
    IShellFolder_GetUIObjectOf(parent, hwnd, (UINT)count, kids, &IID_IContextMenu, NULL, (void **)&cm);
done:
    if (parent) IShellFolder_Release(parent);
    for (int i = 0; i < n; i++) CoTaskMemFree(abs[i]);
    free(abs);
    free(kids);
    return cm;
}

/* The menu of a folder's empty space: New, Paste, view verbs from extensions, Properties of the folder. */
static IContextMenu *folder_menu(HWND hwnd, const wchar_t *folder) {
    PIDLIST_ABSOLUTE pidl = NULL;
    IShellFolder *sf = NULL;
    IContextMenu *cm = NULL;
    if (FAILED(SHParseDisplayName(folder, NULL, &pidl, 0, NULL))) return NULL;
    if (SUCCEEDED(SHBindToObject(NULL, pidl, NULL, &IID_IShellFolder, (void **)&sf))) {
        IShellFolder_CreateViewObject(sf, hwnd, &IID_IContextMenu, (void **)&cm);
        IShellFolder_Release(sf);
    }
    CoTaskMemFree(pidl);
    return cm;
}

static bool invoke(IContextMenu *cm, HWND hwnd, const char *verb, UINT id, const wchar_t *folder, POINT at) {
    CMINVOKECOMMANDINFOEX ci = { sizeof ci };
    ci.fMask = CMIC_MASK_UNICODE | CMIC_MASK_PTINVOKE | CMIC_MASK_ASYNCOK;
    if (GetKeyState(VK_CONTROL) < 0) ci.fMask |= CMIC_MASK_CONTROL_DOWN;
    if (GetKeyState(VK_SHIFT) < 0) ci.fMask |= CMIC_MASK_SHIFT_DOWN;
    ci.hwnd = hwnd;
    ci.lpVerb = verb ? verb : MAKEINTRESOURCEA(id - CMD_FIRST);
    ci.lpVerbW = verb ? NULL : MAKEINTRESOURCEW(id - CMD_FIRST);
    wchar_t wverb[64];
    if (verb) { MultiByteToWideChar(CP_UTF8, 0, verb, -1, wverb, 64); ci.lpVerbW = wverb; }
    ci.lpDirectoryW = folder;
    ci.nShow = SW_SHOWNORMAL;
    ci.ptInvoke = at;
    return SUCCEEDED(IContextMenu_InvokeCommand(cm, (CMINVOKECOMMANDINFO *)&ci));
}

ShellMenuResult shell_menu_show(const wchar_t *folder, const wchar_t *const *paths, int count) {
    HWND hwnd = GetActiveWindow();
    IContextMenu *cm = count > 0 ? items_menu(hwnd, paths, count) : folder ? folder_menu(hwnd, folder) : NULL;
    if (!cm) return SHELL_MENU_FAILED;
    ShellMenuResult res = SHELL_MENU_NONE;
    HMENU pop = CreatePopupMenu();
    UINT flags = CMF_NORMAL | CMF_EXPLORE | CMF_CANRENAME;
    if (GetKeyState(VK_SHIFT) < 0) flags |= CMF_EXTENDEDVERBS;   /* Shift+right-click, as in Explorer */
    if (pop && SUCCEEDED(IContextMenu_QueryContextMenu(cm, pop, 0, CMD_FIRST, CMD_LAST, flags))) {
        IContextMenu_QueryInterface(cm, &IID_IContextMenu2, (void **)&menu2);
        IContextMenu_QueryInterface(cm, &IID_IContextMenu3, (void **)&menu3);
        SetWindowSubclass(hwnd, forward, 1, 0);
        POINT at;
        GetCursorPos(&at);
        UINT id = (UINT)TrackPopupMenuEx(pop, TPM_RETURNCMD | TPM_RIGHTBUTTON, at.x, at.y, hwnd, NULL);
        RemoveWindowSubclass(hwnd, forward, 1);
        if (id >= CMD_FIRST) {
            char verb[64] = "";
            if (FAILED(IContextMenu_GetCommandString(cm, id - CMD_FIRST, GCS_VERBA, NULL, verb, sizeof verb)))
                verb[0] = 0;
            if (!_stricmp(verb, "rename")) res = SHELL_MENU_RENAME;
            else res = invoke(cm, hwnd, NULL, id, folder, at) ? SHELL_MENU_RAN : SHELL_MENU_FAILED;
        }
        if (menu3) { IContextMenu3_Release(menu3); menu3 = NULL; }
        if (menu2) { IContextMenu2_Release(menu2); menu2 = NULL; }
    } else {
        res = SHELL_MENU_FAILED;
    }
    if (pop) DestroyMenu(pop);
    IContextMenu_Release(cm);
    return res;
}

bool shell_verb(const char *verb, const wchar_t *folder, const wchar_t *const *paths, int count) {
    HWND hwnd = GetActiveWindow();
    IContextMenu *cm = count > 0 ? items_menu(hwnd, paths, count) : folder ? folder_menu(hwnd, folder) : NULL;
    if (!cm) return false;
    /* Some handlers only answer verbs they have put in a menu. */
    HMENU pop = CreatePopupMenu();
    if (pop) IContextMenu_QueryContextMenu(cm, pop, 0, CMD_FIRST, CMD_LAST, CMF_NORMAL | CMF_EXPLORE);
    POINT at;
    GetCursorPos(&at);
    bool ok = invoke(cm, hwnd, verb, 0, folder, at);
    if (pop) DestroyMenu(pop);
    IContextMenu_Release(cm);
    return ok;
}

bool shell_properties(const wchar_t *path) {
    return SHObjectProperties(GetActiveWindow(), SHOP_FILEPATH, path, NULL) != FALSE;
}
