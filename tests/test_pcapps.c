/* test_pcapps.c: the installed apps, the startup apps and the disk files (src/pcapps.h, src/plat/win/pcapps.c).
 *
 * HKEY_CURRENT_USER and HKEY_LOCAL_MACHINE of this process point to a private hive in a temporary folder before the first read, so no test reads or
 * writes the registry of the PC. If the hive does not load, the tests of the registry do not run. No test starts an uninstaller of the PC. */
#include "test.h"

#include <stdlib.h>

#include "pcapps.h"
#include "plat/plat.h"
#include "plat/plat_pcapps.h"

static bool known_file(const char *p, void *u) { (void)u; return !_stricmp(p, "C:\\Program Files\\My App\\un.exe") || !_stricmp(p, "C:\\Tools\\un.exe") || !_stricmp(p, "rundll32.exe"); }

static bool split(const char *cmd, bool msi, const char *key, const char *exe, const char *args) {
    char e[600], a[600];
    bool ok = pc_uninstall_split(cmd, msi, key, known_file, NULL, e, sizeof e, a, sizeof a);
    if (!exe) return !ok && !e[0];
    return ok && !strcmp(e, exe) && !strcmp(a, args);
}

TEST(uninstall_commands) {
    CHECK(split("\"C:\\Program Files\\My App\\un.exe\" /S  /x", false, "App", "C:\\Program Files\\My App\\un.exe", "/S  /x"));
    CHECK(split("C:\\Program Files\\My App\\un.exe /S", false, "App", "C:\\Program Files\\My App\\un.exe", "/S"));
    CHECK(split("C:\\Program Files\\My App\\un", false, "App", "C:\\Program Files\\My App\\un.exe", ""));
    CHECK(split("C:\\Tools\\un.exe", false, "App", "C:\\Tools\\un.exe", ""));
    CHECK(split("rundll32.exe a.dll,Remove", false, "App", "rundll32.exe", "a.dll,Remove"));
    CHECK(split("MsiExec.exe /I{11111111-2222-3333-4444-555555555555}", true, "{11111111-2222-3333-4444-555555555555}", "msiexec.exe",
                "/x {11111111-2222-3333-4444-555555555555}"));
    CHECK(split("", true, "{1111}", NULL, NULL));
    CHECK(split("C:\\Gone\\un.exe /S", false, "App", NULL, NULL));
    CHECK(split("\"C:\\Tools\\un.exe", false, "App", NULL, NULL));      /* no end of the quotes */
    CHECK(split("", false, "App", NULL, NULL) && split(NULL, false, NULL, NULL, NULL));
}

TEST(folders_to_measure) {
    CHECK(pc_folder_ok("C:\\Program Files\\My App", "C:\\Windows"));
    CHECK(pc_folder_ok("C:\\Program Files\\My App\\", "C:\\Windows"));
    CHECK(!pc_folder_ok("C:\\", "C:\\Windows") && !pc_folder_ok("C:\\Program Files", "C:\\Windows") && !pc_folder_ok("C:\\Program Files\\", "C:\\Windows"));
    CHECK(!pc_folder_ok("C:\\Windows\\System32", "C:\\Windows") && pc_folder_ok("C:\\Windows Kits\\10", "C:\\Windows"));
    CHECK(!pc_folder_ok("", "C:\\Windows") && !pc_folder_ok("My App", "C:\\Windows") && !pc_folder_ok("\\\\nas\\apps\\x", "C:\\Windows"));
    CHECK(!pc_folder_ok("C:\\a\\..\\Windows", "C:\\Windows"));
}

#define FT(unix) (((uint64_t)(unix) + 11644473600ull) * 10000000ull)

static void used(uint8_t *d, int64_t unix_time) {
    memset(d, 0, 72);
    uint64_t ft = FT(unix_time);
    memcpy(d + 60, &ft, 8);
}

TEST(last_use) {
    uint8_t d[72];
    wchar_t p[100];
    int64_t when = 0;
    used(d, 1790000000);
    CHECK(pc_used_parse(L"P:\\Gbbyf\\Ncc.rkr", d, 72, p, 100, &when) && when == 1790000000);
    CHECK_WSTR(p, L"C:\\Tools\\App.exe");
    CHECK(!pc_used_parse(L"P:\\n", d, 16, p, 100, &when));       /* an old form */
    CHECK(!pc_used_parse(L"P:\\Gbbyf\\Ncc.rkr", d, 72, p, 5, &when));
    memset(d, 0, 72);
    CHECK(!pc_used_parse(L"P:\\n", d, 72, p, 100, &when));       /* no time */
    memset(d, 255, 72);
    CHECK(!pc_used_parse(L"P:\\n", d, 72, p, 100, &when));
    PcApp a = { .folder = "C:\\Tools\\App\\", .program = "C:\\Else\\a.exe" };
    CHECK(pc_app_owns(&a, "c:\\tools\\app\\x.exe") && pc_app_owns(&a, "C:\\ELSE\\a.exe") && !pc_app_owns(&a, "C:\\Tools\\Apple\\x.exe"));
    PcApp none = { .folder = "", .program = "" };
    CHECK(!pc_app_owns(&none, "C:\\x.exe") && !pc_app_owns(&none, ""));
}

TEST(sort_and_search) {
    PcApp a[3] = { { .id = "1", .name = "beta", .publisher = "Contoso", .size = 5, .last_used = 0 },
                   { .id = "2", .name = "Alpha", .publisher = "", .size = 9, .last_used = 50 },
                   { .id = "3", .name = "Gamma", .publisher = "", .size = 0, .last_used = 20 } };
    CHECK(pc_app_matches(&a[0], "CONT") && pc_app_matches(&a[0], "") && !pc_app_matches(&a[1], "cont"));
    pc_apps_sort(a, 3, PC_BY_SIZE);
    CHECK(a[0].size == 9 && a[2].size == 0);
    pc_apps_sort(a, 3, PC_BY_NAME);
    CHECK(!strcmp(a[0].name, "Alpha") && !strcmp(a[1].name, "beta"));
    pc_apps_sort(a, 3, PC_BY_USED);
    CHECK(!strcmp(a[0].name, "Gamma") && !strcmp(a[2].name, "beta"));   /* not known: last */
}

TEST(startup_values) {
    uint8_t b[12];
    pc_start_bytes(false, 0x0102030405060708ull, b);
    CHECK(b[0] == 3 && b[1] == 0 && b[4] == 8 && b[11] == 1 && !pc_start_on(b, 12));
    pc_start_bytes(true, 5, b);
    CHECK(b[0] == 2 && b[4] == 0 && pc_start_on(b, 12));
    CHECK(pc_start_on(NULL, 0));
    b[0] = 6; CHECK(pc_start_on(b, 12));
    b[0] = 7; CHECK(!pc_start_on(b, 12));
}

#ifdef _WIN32
static HKEY hive, user, pc;

static bool begin(void) {
    wchar_t file[MAX_PATH * 2];
    fx_path(file, L"private.hiv");
    if (RegLoadAppKeyW(file, &hive, KEY_ALL_ACCESS, REG_PROCESS_APPKEY, 0) != ERROR_SUCCESS) return false;
    return RegCreateKeyExW(hive, L"user", 0, NULL, 0, KEY_ALL_ACCESS, NULL, &user, NULL) == ERROR_SUCCESS &&
           RegCreateKeyExW(hive, L"pc", 0, NULL, 0, KEY_ALL_ACCESS, NULL, &pc, NULL) == ERROR_SUCCESS &&
           RegOverridePredefKey(HKEY_CURRENT_USER, user) == ERROR_SUCCESS && RegOverridePredefKey(HKEY_LOCAL_MACHINE, pc) == ERROR_SUCCESS;
}

static void put(HKEY root, const wchar_t *key, const wchar_t *name, const wchar_t *v) {
    CHECK(RegSetKeyValueW(root, key, name, REG_SZ, v, (DWORD)((wcslen(v) + 1) * 2)) == ERROR_SUCCESS);
}
static void put_n(HKEY root, const wchar_t *key, const wchar_t *name, DWORD v) {
    CHECK(RegSetKeyValueW(root, key, name, REG_DWORD, &v, sizeof v) == ERROR_SUCCESS);
}
#define CV L"Software\\Microsoft\\Windows\\CurrentVersion\\"
#define UN CV L"Uninstall\\"

static PcApp *app_of(PcApp *a, int n, const char *name) {
    for (int i = 0; i < n; i++) if (!strcmp(a[i].name, name)) return &a[i];
    return NULL;
}

TEST(the_list_of_apps) {
    uint8_t d[72];
    put(user, UN L"One", L"DisplayName", L"One App");
    put(user, UN L"One", L"UninstallString", L"\"C:\\Users\\x\\One\\un.exe\"");
    put(user, UN L"One", L"InstallLocation", L"\"C:\\Users\\x\\One\"");
    put(user, UN L"One", L"DisplayIcon", L"\"C:\\Users\\x\\One\\one.exe\",0");
    put(user, UN L"One", L"InstallDate", L"20260102");
    put_n(user, UN L"One", L"EstimatedSize", 2048);
    put(pc, UN L"Two", L"DisplayName", L"Two");
    put(pc, UN L"Two", L"UninstallString", L"x.exe");
    put(pc, UN L"Hidden", L"DisplayName", L"Hidden part");
    put(pc, UN L"Hidden", L"UninstallString", L"x.exe");
    put_n(pc, UN L"Hidden", L"SystemComponent", 1);
    put(pc, UN L"Patch", L"DisplayName", L"A patch");
    put(pc, UN L"Patch", L"UninstallString", L"x.exe");
    put(pc, UN L"Patch", L"ParentKeyName", L"Two");
    put(pc, UN L"NoWay", L"DisplayName", L"No uninstaller");
    put(pc, L"Software\\WOW6432Node\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\Two", L"DisplayName", L"Two");
    put(pc, L"Software\\WOW6432Node\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\Two", L"UninstallString", L"x.exe");
    used(d, 1790000000);
    RegSetKeyValueW(user, CV L"Explorer\\UserAssist\\{CEBFF5CD-ACE2-4F4F-9178-9926F41749EA}\\Count", L"P:\\Hfref\\k\\Bar\\bar.rkr", REG_BINARY, d, 72);
    used(d, 1780000000);
    RegSetKeyValueW(user, CV L"Explorer\\UserAssist\\{F4E57C4B-2036-45F0-A9AB-443BCFE33D9F}\\Count", L"P:\\Fgneg\\Gjb.yax", REG_BINARY, d, 72);
    int n = 0;
    PcApp *a = plat_pc_apps(&n);
    CHECK(n == 2);
    PcApp *one = app_of(a, n, "One App"), *two = app_of(a, n, "Two");
    CHECK(one && two);
    if (one && two) {
        CHECK(one->size == 2048ull << 10 && !one->system && !strcmp(one->id, "user:One"));
        CHECK(!strcmp(one->folder, "C:\\Users\\x\\One") && !strcmp(one->program, "C:\\Users\\x\\One\\one.exe"));
        CHECK(one->installed == 1767312000 && one->last_used == 1790000000);
        CHECK(two->system && two->last_used == 1780000000);
        CHECK(plat_pc_app_there(one->id));
        RegDeleteTreeW(user, UN L"One");
        CHECK(!plat_pc_app_there(one->id));
        CHECK(!plat_pc_name_there("One App") && plat_pc_name_there("two") && plat_pc_name_there("Two"));
        put(user, UN L"One new key", L"DisplayName", L"One App");      /* an update with a new key */
        CHECK(!plat_pc_app_there(one->id) && plat_pc_name_there("One App"));
        RegDeleteTreeW(user, UN L"One new key");
        CHECK(plat_pc_app_there("strange") && plat_pc_app_there("user:"));   /* no proof that an app is gone */
        uint32_t err = 0;
        CHECK(!plat_pc_uninstall(one, NULL, &err) && err == PLAT_ERR_FILE_NOT_FOUND);   /* its program does not exist */
    }
    pc_apps_free(a, n);
}

TEST(the_switch_of_a_startup_app) {
    put(user, CV L"Run", L"Chat", L"C:\\Chat\\chat.exe /min");
    put(pc, CV L"Run", L"Driver", L"C:\\Driver\\d.exe");
    BYTE off[12] = { 3 };
    RegSetKeyValueW(pc, CV L"Explorer\\StartupApproved\\Run", L"Driver", REG_BINARY, off, 12);
    int n = 0;
    PcStart *s = plat_pc_starts(&n), *chat = NULL, *driver = NULL;
    for (int i = 0; i < n; i++) {
        if (!strcmp(s[i].name, "Chat")) chat = &s[i];
        if (!strcmp(s[i].name, "Driver")) driver = &s[i];
    }
    CHECK(chat && driver);
    if (chat && driver) {
        CHECK(chat->on && chat->mine && !driver->on && !driver->mine);
        CHECK(plat_pc_start_set(driver, true) == PLAT_ERR_ACCESS_DENIED);
        CHECK(plat_pc_start_set(chat, false) == 0);
        BYTE b[64];
        DWORD l = sizeof b;
        CHECK(RegGetValueW(user, CV L"Explorer\\StartupApproved\\Run", L"Chat", RRF_RT_REG_BINARY, NULL, b, &l) == ERROR_SUCCESS && l == 12 && b[0] == 3);
        wchar_t w[100];
        l = sizeof w;                      /* the entry itself stays as it was */
        CHECK(RegGetValueW(user, CV L"Run", L"Chat", RRF_RT_REG_SZ, NULL, w, &l) == ERROR_SUCCESS && !wcscmp(w, L"C:\\Chat\\chat.exe /min"));
        int m = 0;
        PcStart *t = plat_pc_starts(&m);
        bool off_now = false;
        for (int i = 0; i < m; i++) if (!strcmp(t[i].name, "Chat")) off_now = !t[i].on;
        CHECK(off_now);
        pc_starts_free(t, m);
        CHECK(plat_pc_start_set(chat, true) == 0);
        l = sizeof b;
        CHECK(RegGetValueW(user, CV L"Explorer\\StartupApproved\\Run", L"Chat", RRF_RT_REG_BINARY, NULL, b, &l) == ERROR_SUCCESS && b[0] == 2);
        PcStart gone = *chat;
        gone.key = "Not there";
        CHECK(plat_pc_start_set(&gone, false) == PLAT_ERR_FILE_NOT_FOUND);
    }
    pc_starts_free(s, n);
}

TEST(disk_files) {
    wchar_t base[MAX_PATH * 2], docker[MAX_PATH * 2];
    fx_dir(L"wsl"); fx_file(L"wsl\\ext4.vhdx", "12345678");
    fx_dir(L"local"); fx_dir(L"local\\Docker"); fx_dir(L"local\\Docker\\wsl"); fx_dir(L"local\\Docker\\wsl\\disk");
    fx_file(L"local\\Docker\\wsl\\disk\\docker_data.vhdx", "x");
    fx_path(base, L"wsl");
    fx_path(docker, L"local");
    SetEnvironmentVariableW(L"LOCALAPPDATA", docker);
    put(user, CV L"Lxss\\{1}", L"DistributionName", L"Ubuntu");
    put(user, CV L"Lxss\\{1}", L"BasePath", base);
    put(user, CV L"Lxss\\{2}", L"DistributionName", L"Gone");
    put(user, CV L"Lxss\\{2}", L"BasePath", L"C:\\no\\such\\folder");
    int n = 0;
    PcDisk *d = plat_pc_disks(&n);
    CHECK(n == 2);
    if (n == 2) {
        CHECK(!d[0].docker && !strcmp(d[0].name, "Ubuntu") && d[0].bytes > 0 && strstr(d[0].path, "ext4.vhdx"));
        CHECK(d[1].docker && strstr(d[1].path, "docker_data.vhdx"));
    }
    pc_disks_free(d, n);
}

TEST(size_of_a_folder) {
    PlatAtomic stop = 0;
    char u[MAX_PATH * 3];
    wchar_t p[MAX_PATH * 2];
    fx_dir(L"app"); fx_dir(L"app\\sub"); fx_file(L"app\\a", "1234"); fx_file(L"app\\sub\\b", "56");
    fx_path(p, L"app");
    WideCharToMultiByte(CP_UTF8, 0, p, -1, u, sizeof u, NULL, NULL);
    CHECK(plat_pc_folder_bytes(u, &stop) == 6);
    stop = 1;
    CHECK(plat_pc_folder_bytes(u, &stop) == 0);
}

/* `test_pcapps read` reads the lists of this PC and prints only counts, with no names. It changes nothing. */
static int read_real(void) {
    PlatAtomic stop = 0;
    int na = 0, ns = 0, nd = 0, sized = 0, used = 0, folder = 0, ready = 0, on = 0, mine = 0;
    ULONGLONG t0 = GetTickCount64();
    PcApp *a = plat_pc_apps(&na);
    ULONGLONG t1 = GetTickCount64();
    PcStart *s = plat_pc_starts(&ns);
    PcDisk *d = plat_pc_disks(&nd);
    for (int i = 0; i < na; i++) {
        sized += a[i].size > 0; used += a[i].last_used > 0; folder += a[i].folder && a[i].folder[0]; ready += a[i].uninstall && a[i].uninstall[0];
    }
    for (int i = 0; i < ns; i++) { on += s[i].on; mine += s[i].mine; }
    printf("apps %d in %llu ms: size %d, last use %d, folder %d, uninstall command %d\n", na, t1 - t0, sized, used, folder, ready);
    printf("startup apps %d: on %d, only this user %d\n", ns, on, mine);
    for (int i = 0; i < nd; i++) printf("disk %d: %s, %.1f GB\n", i, d[i].docker ? "Docker" : "WSL", (double)d[i].bytes / 1e9);
    printf("update downloads: %.2f GB\n", (double)plat_pc_update_bytes(&stop) / 1e9);
    pc_apps_free(a, na); pc_starts_free(s, ns); pc_disks_free(d, nd);
    return 0;
}
#endif

int wmain(int argc, wchar_t **argv) {
#ifdef _WIN32
    if (argc > 1 && !wcscmp(argv[1], L"read")) return read_real();
#else
    (void)argc; (void)argv;
#endif
    fx_begin(L"pcapps");
    RUN(uninstall_commands);
    RUN(folders_to_measure);
    RUN(last_use);
    RUN(sort_and_search);
    RUN(startup_values);
#ifdef _WIN32
    if (begin()) {
        RUN(the_list_of_apps);
        RUN(the_switch_of_a_startup_app);
        RUN(disk_files);
        RUN(size_of_a_folder);
    } else CHECK(!"the private hive did not load");
    RegOverridePredefKey(HKEY_CURRENT_USER, NULL);
    RegOverridePredefKey(HKEY_LOCAL_MACHINE, NULL);
    RegCloseKey(user); RegCloseKey(pc); RegCloseKey(hive);
#endif
    fx_end();
    return TEST_EXIT();
}
