/* links.c: magnet links and .torrent files (plat_links.h). cmake/NSIS.template.in removes the same keys at the uninstall. */
#include "win.h"

#include <shellapi.h>
#include <shlobj.h>

#include "../plat_links.h"

#define CLASSES L"Software\\Classes\\"
#define OWN     L"Software\\Conqueror\\Downloads"
#define CAPS    OWN L"\\Capabilities"
#define APP     L"Conqueror Downloads"

static bool put(const wchar_t *key, const wchar_t *name, const wchar_t *v) {
    return RegSetKeyValueW(HKEY_CURRENT_USER, key, name, REG_SZ, v, (DWORD)((wcslen(v) + 1) * sizeof(wchar_t))) == ERROR_SUCCESS;
}
static bool get(HKEY root, const wchar_t *key, const wchar_t *name, wchar_t *out, DWORD cap) {
    DWORD n = cap * sizeof(wchar_t);
    return RegGetValueW(root, key, name, RRF_RT_REG_SZ | RRF_RT_REG_EXPAND_SZ | RRF_NOEXPAND, NULL, out, &n) == ERROR_SUCCESS;
}

static bool command(wchar_t *exe, wchar_t *cmd, size_t cap) {
    DWORD n = GetModuleFileNameW(NULL, exe, (DWORD)cap);
    return n && n < cap && swprintf(cmd, cap + 32, L"\"%ls\" --download \"%%1\"", exe) > 0;
}

/* One class with the command. protocol: a class for links. */
static bool class_of(const wchar_t *key, const wchar_t *title, const wchar_t *exe, const wchar_t *cmd, bool protocol) {
    wchar_t k[128], icon[MAX_PATH * 2 + 8];
    swprintf(icon, ARRAYSIZE(icon), L"%ls,0", exe);
    bool ok = put(key, NULL, title) && (!protocol || put(key, L"URL Protocol", L""));
    swprintf(k, ARRAYSIZE(k), L"%ls\\DefaultIcon", key);
    ok = ok && put(k, NULL, icon);
    swprintf(k, ARRAYSIZE(k), L"%ls\\shell\\open\\command", key);
    return ok && put(k, NULL, cmd);
}

bool plat_links_can(void) { return true; }

bool plat_links_on(void) {
    wchar_t exe[MAX_PATH * 2], want[MAX_PATH * 2 + 32], have[MAX_PATH * 2 + 32];
    return command(exe, want, MAX_PATH * 2) &&
           get(HKEY_CURRENT_USER, CLASSES L"Conqueror.Magnet\\shell\\open\\command", NULL, have, ARRAYSIZE(have)) && !_wcsicmp(have, want);
}

/* The keys of "magnet" are ours only when we made them and no other program changed the command since then. */
static bool own_magnet(void) {
    wchar_t a[MAX_PATH * 2 + 32], b[MAX_PATH * 2 + 32];
    return get(HKEY_CURRENT_USER, OWN, L"OwnMagnet", a, ARRAYSIZE(a)) &&
           get(HKEY_CURRENT_USER, CLASSES L"magnet\\shell\\open\\command", NULL, b, ARRAYSIZE(b)) && !_wcsicmp(a, b);
}

static void remove_all(void) {
    if (own_magnet()) RegDeleteTreeW(HKEY_CURRENT_USER, CLASSES L"magnet");
    RegDeleteTreeW(HKEY_CURRENT_USER, CLASSES L"Conqueror.Magnet");
    RegDeleteTreeW(HKEY_CURRENT_USER, CLASSES L"Conqueror.Torrent");
    RegDeleteKeyValueW(HKEY_CURRENT_USER, CLASSES L".torrent\\OpenWithProgids", L"Conqueror.Torrent");
    RegDeleteKeyValueW(HKEY_CURRENT_USER, L"Software\\RegisteredApplications", APP);
    RegDeleteTreeW(HKEY_CURRENT_USER, OWN);
}

bool plat_links_set(bool on) {
    if (plat_test_run()) return false;   /* a hidden test never changes the PC of the user */
    wchar_t exe[MAX_PATH * 2], cmd[MAX_PATH * 2 + 32], have[8];
    bool ok = true;
    remove_all();
    if (on) {
        ok = command(exe, cmd, MAX_PATH * 2) && class_of(CLASSES L"Conqueror.Magnet", L"URL:Magnet link", exe, cmd, true) &&
             class_of(CLASSES L"Conqueror.Torrent", L"Torrent", exe, cmd, false) &&
             put(CLASSES L".torrent\\OpenWithProgids", L"Conqueror.Torrent", L"") &&
             put(CAPS, L"ApplicationName", L"Conqueror") && put(CAPS, L"ApplicationDescription", L"Downloads of Conqueror") &&
             put(CAPS L"\\UrlAssociations", L"magnet", L"Conqueror.Magnet") &&
             put(CAPS L"\\FileAssociations", L".torrent", L"Conqueror.Torrent") &&
             put(L"Software\\RegisteredApplications", APP, CAPS);
        /* No program has magnet links: then Windows needs this key to know that they exist. */
        LSTATUS st = RegGetValueW(HKEY_CLASSES_ROOT, L"magnet", L"URL Protocol", RRF_RT_ANY, NULL, have, &(DWORD){ sizeof have });
        if (ok && st == ERROR_FILE_NOT_FOUND)
            ok = put(OWN, L"OwnMagnet", cmd) && class_of(CLASSES L"magnet", L"URL:Magnet link", exe, cmd, true);
        if (!ok) remove_all();
    }
    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, NULL, NULL);
    return ok;
}

void plat_links_choose(void) {
    if (!plat_test_run()) ShellExecuteW(NULL, L"open", L"ms-settings:defaultapps?registeredAppUser=" APP, NULL, NULL, SW_SHOWNORMAL);
}
