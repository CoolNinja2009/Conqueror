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
#include <stddef.h>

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

/* The id of the menu item whose verb is `verb`, searching submenus too; 0 if none. */
static UINT find_verb(IContextMenu *cm, HMENU m, const char *verb) {
    int n = GetMenuItemCount(m);
    for (int i = 0; i < n; i++) {
        MENUITEMINFOW mi = { sizeof mi };
        mi.fMask = MIIM_ID | MIIM_SUBMENU;
        if (!GetMenuItemInfoW(m, (UINT)i, TRUE, &mi)) continue;
        if (mi.hSubMenu) {
            UINT id = find_verb(cm, mi.hSubMenu, verb);
            if (id) return id;
            continue;
        }
        if (mi.wID < CMD_FIRST || mi.wID > CMD_LAST) continue;
        char v[96] = "";
        if (SUCCEEDED(IContextMenu_GetCommandString(cm, mi.wID - CMD_FIRST, GCS_VERBA, NULL, v, sizeof v)) &&
            !_stricmp(v, verb))
            return mi.wID;
    }
    return 0;
}

/* Windows' share sheet (Windows.ModernShare) for the items, when their menu offers it. */
/* A site for the share handler: it asks its site, through IServiceProvider, for the window to anchor the sheet to
 * (IOleWindow), and fails with ERROR_INVALID_WINDOW_HANDLE without one; ci.hwnd alone isn't enough. */
typedef struct Site { IOleWindow win; IServiceProvider sp; LONG refs; HWND hwnd; } Site;
#define SITE_OF_SP(p) ((Site *)((char *)(p) - offsetof(Site, sp)))
static ULONG site_addref(Site *s) { return (ULONG)InterlockedIncrement(&s->refs); }
static ULONG site_unref(Site *s) {
    LONG n = InterlockedDecrement(&s->refs);
    if (!n) free(s);
    return (ULONG)n;
}
static HRESULT site_query(Site *s, REFIID riid, void **out) {
    if (IsEqualIID(riid, &IID_IUnknown) || IsEqualIID(riid, &IID_IOleWindow)) *out = &s->win;
    else if (IsEqualIID(riid, &IID_IServiceProvider)) *out = &s->sp;
    else { *out = NULL; return E_NOINTERFACE; }
    site_addref(s);
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE win_qi(IOleWindow *me, REFIID riid, void **out) { return site_query((Site *)me, riid, out); }
static ULONG STDMETHODCALLTYPE win_add(IOleWindow *me) { return site_addref((Site *)me); }
static ULONG STDMETHODCALLTYPE win_release(IOleWindow *me) { return site_unref((Site *)me); }
static HRESULT STDMETHODCALLTYPE win_window(IOleWindow *me, HWND *out) { *out = ((Site *)me)->hwnd; return S_OK; }
static HRESULT STDMETHODCALLTYPE win_help(IOleWindow *me, BOOL on) { (void)me; (void)on; return E_NOTIMPL; }
static IOleWindowVtbl win_vtbl = { win_qi, win_add, win_release, win_window, win_help };

static HRESULT STDMETHODCALLTYPE sp_qi(IServiceProvider *me, REFIID riid, void **out) { return site_query(SITE_OF_SP(me), riid, out); }
static ULONG STDMETHODCALLTYPE sp_add(IServiceProvider *me) { return site_addref(SITE_OF_SP(me)); }
static ULONG STDMETHODCALLTYPE sp_release(IServiceProvider *me) { return site_unref(SITE_OF_SP(me)); }
/* The window is all this site has to give, whichever service it's asked for. */
static HRESULT STDMETHODCALLTYPE sp_service(IServiceProvider *me, REFGUID service, REFIID riid, void **out) {
    (void)service;
    if (!IsEqualIID(riid, &IID_IOleWindow)) { *out = NULL; return E_NOINTERFACE; }
    return site_query(SITE_OF_SP(me), riid, out);
}
static IServiceProviderVtbl sp_vtbl = { sp_qi, sp_add, sp_release, sp_service };

static Site *site_new(HWND hwnd) {
    Site *s = calloc(1, sizeof *s);
    if (!s) return NULL;
    s->win.lpVtbl = &win_vtbl;
    s->sp.lpVtbl = &sp_vtbl;
    s->refs = 1;
    s->hwnd = hwnd;
    return s;
}

bool shell_share(const wchar_t *const *paths, int count) {
    HWND hwnd = GetActiveWindow();
    IContextMenu *cm = items_menu(hwnd, paths, count);
    if (!cm) return false;
    bool ok = false;
    HMENU pop = CreatePopupMenu();
    if (pop && SUCCEEDED(IContextMenu_QueryContextMenu(cm, pop, 0, CMD_FIRST, CMD_LAST, CMF_NORMAL | CMF_EXPLORE))) {
        UINT id = find_verb(cm, pop, "Windows.ModernShare");
        if (id) {
            IObjectWithSite *ows = NULL;
            Site *site = site_new(hwnd);
            if (site && SUCCEEDED(IContextMenu_QueryInterface(cm, &IID_IObjectWithSite, (void **)&ows)))
                IObjectWithSite_SetSite(ows, (IUnknown *)&site->win);
            CMINVOKECOMMANDINFOEX ci = { sizeof ci };
            ci.fMask = CMIC_MASK_UNICODE;
            ci.hwnd = hwnd;
            ci.lpVerb = MAKEINTRESOURCEA(id - CMD_FIRST);
            ci.lpVerbW = MAKEINTRESOURCEW(id - CMD_FIRST);
            ci.nShow = SW_SHOWNORMAL;
            ok = SUCCEEDED(IContextMenu_InvokeCommand(cm, (CMINVOKECOMMANDINFO *)&ci));
            if (ows) { IObjectWithSite_SetSite(ows, NULL); IObjectWithSite_Release(ows); }
            if (site) site_unref(site);
        }
    }
    if (pop) DestroyMenu(pop);
    IContextMenu_Release(cm);
    return ok;
}

/* Whether this Windows has the share sheet's menu handler at all (Windows 10 1803 and later). */
bool shell_can_share(void) {
    static int known = -1;
    if (known < 0) {
        HKEY k;
        known = RegOpenKeyExW(HKEY_CLASSES_ROOT, L"AllFilesystemObjects\\shellex\\ContextMenuHandlers\\ModernSharing", 0,
                              KEY_READ, &k) == ERROR_SUCCESS;
        if (known) RegCloseKey(k);
    }
    return known == 1;
}

bool shell_properties(const wchar_t *path) {
    return SHObjectProperties(GetActiveWindow(), SHOP_FILEPATH, path, NULL) != FALSE;
}
