/* The default file manager (plat_fm.h): the path classes, and set, state and undo against a test key
 * (HKCU\Software\Conqueror\Test\fm, never the real Software\Classes). An earlier value must come back after the
 * undo, and the keys that the set made must go. */
#include "test.h"
#include "plat/plat_fm.h"

#define ROOT L"Software\\Conqueror\\Test\\fm"
#define OPEN_KEY ROOT L"\\Classes\\Folder\\shell\\open\\command"
#define EXPLORE_KEY ROOT L"\\Classes\\Folder\\shell\\explore\\command"
#define WINE_KEY ROOT L"\\Classes\\CLSID\\{52205fd8-5dfb-447d-801a-d0b52f2e83e1}"

static bool read_value(const wchar_t *key, const wchar_t *name, wchar_t *out, DWORD cap) {
    DWORD size = cap * sizeof(wchar_t);
    return RegGetValueW(HKEY_CURRENT_USER, key, name, RRF_RT_REG_SZ | RRF_RT_REG_EXPAND_SZ | RRF_NOEXPAND, NULL, out,
                        &size) == ERROR_SUCCESS;
}

static bool key_exists(const wchar_t *key) {
    HKEY h;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, key, 0, KEY_READ, &h) != ERROR_SUCCESS) return false;
    RegCloseKey(h);
    return true;
}

TEST(classify) {
    wchar_t dir[MAX_PATH * 2];
    fx_path(dir, L"folder");
    CHECK(plat_fm_classify(dir) == PLAT_FM_TO_FOLDER);
    CHECK(plat_fm_classify(L"C:\\") == PLAT_FM_TO_FOLDER);
    CHECK(plat_fm_classify(NULL) == PLAT_FM_TO_HOME);
    CHECK(plat_fm_classify(L"") == PLAT_FM_TO_HOME);
    CHECK(plat_fm_classify(L"::{20D04FE0-3AEA-1069-A2D8-08002B30309D}") == PLAT_FM_TO_PC);
    CHECK(plat_fm_classify(L"shell:MyComputerFolder") == PLAT_FM_TO_PC);
    CHECK(plat_fm_classify(L"::{F874310E-B6B7-47DC-BC84-B9E6B38F5903}") == PLAT_FM_TO_HOME);
    CHECK(plat_fm_classify(L"::{26EE0668-A00A-44D7-9371-BEB064C98683}") == PLAT_FM_TO_EXPLORER);   /* Control Panel */
    CHECK(plat_fm_classify(L"::{645FF040-5081-101B-9F08-00AA002F954E}") == PLAT_FM_TO_EXPLORER);   /* Recycle Bin */
    CHECK(plat_fm_classify(L"shell:RecycleBinFolder") == PLAT_FM_TO_EXPLORER);
    wchar_t file[MAX_PATH * 2], missing[MAX_PATH * 2];
    fx_path(file, L"folder\\a.txt");
    fx_path(missing, L"no such folder");
    CHECK(plat_fm_classify(file) == PLAT_FM_TO_EXPLORER);      /* not a folder: Explorer shows its own error */
    CHECK(plat_fm_classify(missing) == PLAT_FM_TO_EXPLORER);
}

TEST(set_state_undo) {
    RegDeleteTreeW(HKEY_CURRENT_USER, ROOT);
    /* an earlier value of another program on the open verb */
    HKEY h;
    CHECK(RegCreateKeyExW(HKEY_CURRENT_USER, OPEN_KEY, 0, NULL, 0, KEY_WRITE, NULL, &h, NULL) == ERROR_SUCCESS);
    const wchar_t *before = L"\"C:\\Other\\other.exe\" \"%1\"";
    RegSetValueExW(h, NULL, 0, REG_EXPAND_SZ, (const BYTE *)before, (DWORD)((wcslen(before) + 1) * sizeof(wchar_t)));
    RegCloseKey(h);

    const wchar_t *launcher = L"C:\\Program Files\\Conqueror\\ConquerorOpen.exe";
    CHECK(plat_fm_state(PLAT_FM_USER, launcher) == PLAT_FM_OFF);
    CHECK(plat_fm_set(PLAT_FM_USER, launcher) == PLAT_ERR_SUCCESS);
    CHECK(plat_fm_state(PLAT_FM_USER, launcher) == PLAT_FM_ON);
    wchar_t v[600];
    CHECK(read_value(OPEN_KEY, NULL, v, 600) && wcscmp(v, L"\"C:\\Program Files\\Conqueror\\ConquerorOpen.exe\" \"%1\"") == 0);
    CHECK(read_value(OPEN_KEY, L"DelegateExecute", v, 600) && v[0] == 0);
    CHECK(read_value(EXPLORE_KEY, NULL, v, 600));
    CHECK(read_value(WINE_KEY L"\\shell\\opennewwindow\\command", NULL, v, 600) &&
          wcscmp(v, L"\"C:\\Program Files\\Conqueror\\ConquerorOpen.exe\"") == 0);

    /* a second set keeps the first saved values (not ours) */
    CHECK(plat_fm_set(PLAT_FM_USER, launcher) == PLAT_ERR_SUCCESS);

    /* another launcher path (Conqueror moved) is not "on" */
    CHECK(plat_fm_state(PLAT_FM_USER, L"D:\\Elsewhere\\ConquerorOpen.exe") == PLAT_FM_RESET);

    /* Windows (or another app) resets one value */
    CHECK(RegOpenKeyExW(HKEY_CURRENT_USER, OPEN_KEY, 0, KEY_SET_VALUE, &h) == ERROR_SUCCESS);
    RegDeleteValueW(h, L"DelegateExecute");
    RegCloseKey(h);
    CHECK(plat_fm_state(PLAT_FM_USER, launcher) == PLAT_FM_RESET);

    CHECK(plat_fm_undo(PLAT_FM_USER) == PLAT_ERR_SUCCESS);
    CHECK(plat_fm_state(PLAT_FM_USER, launcher) == PLAT_FM_OFF);
    CHECK(read_value(OPEN_KEY, NULL, v, 600) && wcscmp(v, before) == 0);       /* the earlier value is back */
    CHECK(!read_value(OPEN_KEY, L"DelegateExecute", v, 600));                  /* there was none */
    CHECK(!key_exists(ROOT L"\\Classes\\Folder\\shell\\explore"));            /* made by the set: gone */
    CHECK(!key_exists(WINE_KEY));
    CHECK(!key_exists(ROOT L"\\Saved"));
    CHECK(key_exists(OPEN_KEY));                                               /* it was there before */

    CHECK(plat_fm_undo(PLAT_FM_USER) == PLAT_ERR_SUCCESS);                     /* nothing saved: nothing to do */
    RegDeleteTreeW(HKEY_CURRENT_USER, ROOT);
    RegDeleteKeyW(HKEY_CURRENT_USER, L"Software\\Conqueror\\Test");
}

TEST(no_earlier_keys) {
    RegDeleteTreeW(HKEY_CURRENT_USER, ROOT);
    const wchar_t *launcher = L"C:\\C\\ConquerorOpen.exe";
    CHECK(plat_fm_set(PLAT_FM_USER, launcher) == PLAT_ERR_SUCCESS);
    CHECK(plat_fm_state(PLAT_FM_USER, launcher) == PLAT_FM_ON);
    CHECK(plat_fm_undo(PLAT_FM_USER) == PLAT_ERR_SUCCESS);
    CHECK(!key_exists(ROOT L"\\Classes\\Folder"));                            /* all of it was ours */
    CHECK(!key_exists(ROOT L"\\Classes\\CLSID"));
    RegDeleteTreeW(HKEY_CURRENT_USER, ROOT);
    RegDeleteKeyW(HKEY_CURRENT_USER, L"Software\\Conqueror\\Test");
}

TEST(shared_memory) {
    plat_fm_publish_folder(L"C:\\Work\\Now");
    wchar_t got[300];
    CHECK(plat_fm_last_folder(got, 300) && wcscmp(got, L"C:\\Work\\Now") == 0);
    CHECK(!plat_fm_explorer_marked(L"C:\\Work\\Now"));
}

#define OWN_KEY L"Software\\Conqueror\\DefaultFM"
static bool own_value(const wchar_t *name) { return RegGetValueW(HKEY_CURRENT_USER, OWN_KEY, name, RRF_RT_REG_DWORD, NULL, NULL, NULL) == ERROR_SUCCESS; }

/* The option values keep counts ("Asked") and flags ("Decided"). The test puts the values of this user back, and removes what was not there. */
TEST(option_values) {
    bool had_key = key_exists(OWN_KEY), had_parent = key_exists(L"Software\\Conqueror"), had_asked = own_value(L"Asked"), had_decided = own_value(L"Decided");
    uint32_t asked = plat_fm_option_value(PLAT_FM_OPT_ASKED), decided = plat_fm_option_value(PLAT_FM_OPT_DECIDED);
    CHECK(plat_fm_set_option_value(PLAT_FM_OPT_ASKED, 2) == PLAT_ERR_SUCCESS);
    CHECK(plat_fm_option_value(PLAT_FM_OPT_ASKED) == 2);
    CHECK(plat_fm_option(PLAT_FM_OPT_ASKED));
    CHECK(plat_fm_set_option(PLAT_FM_OPT_DECIDED, true) == PLAT_ERR_SUCCESS);
    CHECK(plat_fm_option_value(PLAT_FM_OPT_DECIDED) == 1);
    CHECK(plat_fm_set_option(PLAT_FM_OPT_DECIDED, false) == PLAT_ERR_SUCCESS);
    CHECK(!plat_fm_option(PLAT_FM_OPT_DECIDED));
    plat_fm_set_option_value(PLAT_FM_OPT_ASKED, asked);
    plat_fm_set_option_value(PLAT_FM_OPT_DECIDED, decided);
    if (!had_asked) RegDeleteKeyValueW(HKEY_CURRENT_USER, OWN_KEY, L"Asked");
    if (!had_decided) RegDeleteKeyValueW(HKEY_CURRENT_USER, OWN_KEY, L"Decided");
    if (!had_key) RegDeleteKeyW(HKEY_CURRENT_USER, OWN_KEY);
    if (!had_parent) RegDeleteKeyW(HKEY_CURRENT_USER, L"Software\\Conqueror");
    CHECK(own_value(L"Asked") == had_asked && own_value(L"Decided") == had_decided && key_exists(OWN_KEY) == had_key);
}

/* The saved copy is gone but our command is still there (an older uninstaller deleted the copy in an update). A new
 * set must not save our own command as the earlier value: the undo removes it. */
TEST(lost_saved_copy) {
    RegDeleteTreeW(HKEY_CURRENT_USER, ROOT);
    const wchar_t *launcher = L"C:\\C\\ConquerorOpen.exe";
    CHECK(plat_fm_set(PLAT_FM_USER, launcher) == PLAT_ERR_SUCCESS);
    CHECK(RegDeleteTreeW(HKEY_CURRENT_USER, ROOT L"\\Saved") == ERROR_SUCCESS);
    RegDeleteKeyW(HKEY_CURRENT_USER, ROOT L"\\Saved");
    CHECK(plat_fm_set(PLAT_FM_USER, launcher) == PLAT_ERR_SUCCESS);
    CHECK(plat_fm_undo(PLAT_FM_USER) == PLAT_ERR_SUCCESS);
    wchar_t v[600];
    CHECK(!read_value(OPEN_KEY, NULL, v, 600));
    CHECK(!key_exists(OPEN_KEY));
    CHECK(!key_exists(ROOT L"\\Classes\\Folder"));
    CHECK(!key_exists(WINE_KEY L"\\shell\\opennewwindow\\command"));
    RegDeleteTreeW(HKEY_CURRENT_USER, ROOT);
    RegDeleteKeyW(HKEY_CURRENT_USER, L"Software\\Conqueror\\Test");
}

/* Another file manager took a key after the set: the undo gives back only our keys. */
TEST(later_file_manager) {
    RegDeleteTreeW(HKEY_CURRENT_USER, ROOT);
    const wchar_t *other = L"\"C:\\Other\\other.exe\" \"%1\"";
    wchar_t v[600];
    CHECK(plat_fm_set(PLAT_FM_USER, L"C:\\C\\ConquerorOpen.exe") == PLAT_ERR_SUCCESS);
    CHECK(RegSetKeyValueW(HKEY_CURRENT_USER, OPEN_KEY, NULL, REG_SZ, other, (DWORD)((wcslen(other) + 1) * sizeof(wchar_t))) == ERROR_SUCCESS);
    CHECK(plat_fm_undo(PLAT_FM_USER) == PLAT_ERR_SUCCESS);
    CHECK(read_value(OPEN_KEY, NULL, v, 600) && wcscmp(v, other) == 0);
    CHECK(read_value(OPEN_KEY, L"DelegateExecute", v, 600) && v[0] == 0);
    CHECK(!key_exists(EXPLORE_KEY) && !key_exists(WINE_KEY) && !key_exists(ROOT L"\\Saved"));
    RegDeleteTreeW(HKEY_CURRENT_USER, ROOT);
    RegDeleteKeyW(HKEY_CURRENT_USER, L"Software\\Conqueror\\Test");
}

static DWORD separate_now(void) {   /* 99: no value */
    DWORD v = 0, size = sizeof v;
    return RegGetValueW(HKEY_CURRENT_USER, ROOT L"\\Advanced", L"SeparateProcess", RRF_RT_REG_DWORD, NULL, &v, &size) == ERROR_SUCCESS
               ? v : 99;
}
static void separate_put(DWORD v) {
    CHECK(RegSetKeyValueW(HKEY_CURRENT_USER, ROOT L"\\Advanced", L"SeparateProcess", REG_DWORD, &v, sizeof v) == ERROR_SUCCESS);
}

/* The option of File Explorer for a separate process: the earlier value comes back, and a later choice of the user stays. */
TEST(separate_process) {
    RegDeleteTreeW(HKEY_CURRENT_USER, ROOT);
    CHECK(plat_fm_set_separate(false) == PLAT_ERR_SUCCESS);   /* nothing is saved: nothing changes */
    CHECK(separate_now() == 99);
    /* no value before */
    CHECK(plat_fm_set_separate(true) == PLAT_ERR_SUCCESS);
    CHECK(separate_now() == 1);
    CHECK(plat_fm_set_separate(false) == PLAT_ERR_SUCCESS);
    CHECK(separate_now() == 99);
    /* 0 and 1 before; a second "on" must not save our own value */
    for (DWORD before = 0; before < 2; before++) {
        separate_put(before);
        CHECK(plat_fm_set_separate(true) == PLAT_ERR_SUCCESS);
        CHECK(plat_fm_set_separate(true) == PLAT_ERR_SUCCESS);
        CHECK(separate_now() == 1);
        CHECK(plat_fm_set_separate(false) == PLAT_ERR_SUCCESS);
        CHECK(separate_now() == before);
    }
    /* the user turns it off in Folder Options: the next start of the helper and the undo leave it off */
    separate_put(1);
    CHECK(plat_fm_set_separate(true) == PLAT_ERR_SUCCESS);
    separate_put(0);
    CHECK(plat_fm_set_separate(true) == PLAT_ERR_SUCCESS);
    CHECK(separate_now() == 0);
    CHECK(plat_fm_set_separate(false) == PLAT_ERR_SUCCESS);
    CHECK(separate_now() == 0);
    RegDeleteTreeW(HKEY_CURRENT_USER, ROOT);
}

/* AutoPlay goes off and comes back, with its own saved copy. */
TEST(autoplay) {
    DWORD v = 0, size = sizeof v;
    RegDeleteTreeW(HKEY_CURRENT_USER, ROOT);
    CHECK(plat_fm_set_autoplay_off(true) == PLAT_ERR_SUCCESS && plat_fm_set_separate(true) == PLAT_ERR_SUCCESS);
    CHECK(RegGetValueW(HKEY_CURRENT_USER, ROOT L"\\AutoplayHandlers", L"DisableAutoplay", RRF_RT_REG_DWORD, NULL, &v, &size) == ERROR_SUCCESS && v == 1);
    CHECK(plat_fm_set_autoplay_off(false) == PLAT_ERR_SUCCESS);
    size = sizeof v;
    CHECK(RegGetValueW(HKEY_CURRENT_USER, ROOT L"\\AutoplayHandlers", L"DisableAutoplay", RRF_RT_REG_DWORD, NULL, &v, &size) == ERROR_FILE_NOT_FOUND);
    CHECK(separate_now() == 1);
    RegDeleteTreeW(HKEY_CURRENT_USER, ROOT);
}

int main(void) {
    fx_begin(L"fm");
    fx_dir(L"folder");
    fx_file(L"folder\\a.txt", "a");
    plat_fm_test_root(ROOT);
    RUN(classify);
    RUN(set_state_undo);
    RUN(no_earlier_keys);
    RUN(shared_memory);
    RUN(option_values);
    RUN(separate_process);
    RUN(autoplay);
    RUN(lost_saved_copy);
    RUN(later_file_manager);
    plat_fm_test_root(NULL);
    fx_end();
    return TEST_EXIT();
}
