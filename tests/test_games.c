/* test_games.c: the list of installed games, its parsers and the scan (src/games.h, src/games_scan.h).
 * All games are made up. The test does not read the launchers or the registry of this PC, and it starts no program. */
#include "test.h"
#include "games.h"
#include "games_play.h"
#include "games_scan.h"
#include "util.h"
#include "plat/plat.h"
#include "sqlite3.h"

#include <stdarg.h>
#include <stdlib.h>

#define DAY 864000000000ull
#define RL(s) (s), (sizeof(s) - 1)

/* A copy with the exact length, so that a memory checker sees a read after the end. */
static char *cut(const char *s, size_t n) {
    char *b = malloc(n ? n : 1);
    memcpy(b, s, n);
    return b;
}

/* ---- Steam ------------------------------------------------------------------------------------------------------ */

typedef struct Paths { char v[8][260]; int n; } Paths;
static void path_cb(const char *path, void *user) {
    Paths *p = user;
    if (p->n < 8) snprintf(p->v[p->n++], 260, "%s", path);
}

static bool libs(const char *text, size_t len, Paths *p) {
    memset(p, 0, sizeof *p);
    char *b = cut(text, len);
    bool ok = steam_libraries(b, len, path_cb, p);
    free(b);
    return ok;
}

TEST(libraries) {
    static const char new_form[] =
        "\"libraryfolders\"\n{\n"
        "  \"0\" { \"path\" \"C:\\\\Steam\" \"label\" \"\" \"apps\" { \"100\" \"5\" } }\n"
        "  \"1\" { \"path\" \"D:\\\\Games\" }\n"
        "}\n";
    static const char old_form[] =
        "\"LibraryFolders\"\n{\n"
        "  \"TimeNextStatsReport\" \"1700000000\"\n"
        "  \"ContentStatsID\" \"-123\"\n"
        "  \"1\" \"D:\\\\Games\"\n"
        "}\n";
    static const char comments[] =
        "// a comment with a \"quote\" and a {\n"
        "libraryfolders\n{\n  // one more\n  0 { path E:/Lib }\n}\n";
    Paths p;
    CHECK(libs(RL(new_form), &p) && p.n == 2);
    CHECK(!strcmp(p.v[0], "C:\\Steam") && !strcmp(p.v[1], "D:\\Games"));
    CHECK(libs(RL(old_form), &p) && p.n == 1 && !strcmp(p.v[0], "D:\\Games"));
    CHECK(libs(RL(comments), &p) && p.n == 1 && !strcmp(p.v[0], "E:/Lib"));
    CHECK(!libs("", 0, &p) && p.n == 0);
    static const char in_string[] = "\"libraryfolders\"\n{\n \"1\" \"D:\\\\Gam";
    CHECK(!libs(RL(in_string), &p) && p.n == 0);
    static const char in_block[] = "\"libraryfolders\"\n{\n \"0\" { \"path\" \"C:\\\\Steam\" }\n";
    CHECK(!libs(RL(in_block), &p) && p.n == 0);
    static const char zeros[16] = { 0 };
    CHECK(!libs(zeros, sizeof zeros, &p) && p.n == 0);
    static const char other[] = "\"something\" { \"0\" { \"path\" \"C:\\\\x\" } }";
    CHECK(!libs(RL(other), &p) && p.n == 0);
}

static bool manifest(const char *text, size_t len, SteamApp *a) {
    char *b = cut(text, len);
    bool ok = steam_manifest(b, len, a);
    free(b);
    return ok;
}

/* A manifest with these values. NULL: the key is not there. */
static bool make_manifest(const char *id, const char *name, const char *dir, const char *flags, const char *more, SteamApp *a) {
    char t[1024];
    int n = snprintf(t, sizeof t, "\"AppState\"\n{\n");
    const char *keys[] = { "appid", "name", "installdir", "StateFlags" }, *values[] = { id, name, dir, flags };
    for (int i = 0; i < 4; i++)
        if (values[i]) n += snprintf(t + n, sizeof t - (size_t)n, "\t\"%s\"\t\"%s\"\n", keys[i], values[i]);
    n += snprintf(t + n, sizeof t - (size_t)n, "%s}\n", more ? more : "");
    return manifest(t, (size_t)n, a);
}

TEST(manifests) {
    SteamApp a;
    CHECK(make_manifest("100", "Lantern Harbor", "Lantern Harbor", "4",
                        "\t\"SizeOnDisk\"\t\"123456789\"\n\t\"LastPlayed\"\t\"1700000000\"\n", &a));
    CHECK(!strcmp(a.id, "100") && !strcmp(a.name, "Lantern Harbor") && !strcmp(a.dir, "Lantern Harbor"));
    CHECK(a.size == 123456789u && a.played == games_time(1700000000) && a.played != 0);
    CHECK(!make_manifest("100", "A", "A", "2", NULL, &a));
    CHECK(make_manifest("100", "A", "A", "1030", NULL, &a));
    CHECK(!make_manifest("100", NULL, "A", "4", NULL, &a));
    CHECK(!make_manifest("100", "A", NULL, "4", NULL, &a));
    CHECK(!make_manifest("100", "A", "..", "4", NULL, &a));
    CHECK(!make_manifest("100", "A", ".", "4", NULL, &a));
    CHECK(!make_manifest("100", "A", "x/y", "4", NULL, &a));
    CHECK(!make_manifest("100", "A", "x\\\\y", "4", NULL, &a));
    CHECK(!make_manifest("100", "A", "C:", "4", NULL, &a));
    CHECK(!make_manifest("100", "Proton 9.0", "P", "4", NULL, &a));
    CHECK(!make_manifest("228980", "Steamworks Common Redistributables", "S", "4", NULL, &a));
    CHECK(!make_manifest("228980", "A", "A", "4", NULL, &a));
    CHECK(!make_manifest("101", "Steam Linux Runtime 3.0", "R", "4", NULL, &a));
    CHECK(make_manifest("100", "A", "A", "4", NULL, &a) && a.size == 0 && a.played == 0);
    CHECK(make_manifest("100", "A", "A", "4", "\"LastPlayed\" \"0\"\n", &a) && a.played == 0);
    CHECK(make_manifest("100", "A", "A", "4", "\"LastPlayed\" \"86400\"\n", &a) && a.played == 0);
}

TEST(manifest_cut) {
    static const char t[] =
        "\"AppState\"\n{\n\t\"appid\"\t\"100\"\n\t\"name\"\t\"Lantern \\\"Harbor\\\"\"\n\t\"installdir\"\t\"LH\"\n"
        "\t\"StateFlags\"\t\"4\"\n\t\"UserConfig\"\n\t{\n\t\t\"language\"\t\"english\"\n\t}\n}\n";
    size_t n = sizeof t - 1, brace = n - 2;
    int early = 0, late = 0;
    SteamApp a;
    CHECK(t[brace] == '}');
    for (size_t len = 0; len < n; len++) {
        bool ok = manifest(t, len, &a);
        if (len <= brace && ok) early++;
        if (len > brace && !ok) late++;
    }
    CHECK(early == 0);
    CHECK(late == 0);
    CHECK(manifest(t, n, &a) && !strcmp(a.name, "Lantern \"Harbor\""));
}

typedef struct Times { int n; char id[4][16]; uint64_t when[4]; uint32_t minutes[4]; } Times;
static void time_cb(const char *id, uint64_t when, uint32_t minutes, void *user) {
    Times *t = user;
    if (t->n < 4) { snprintf(t->id[t->n], 16, "%s", id); t->minutes[t->n] = minutes; t->when[t->n++] = when; }
}

TEST(played) {
    static const char t[] =
        "\"UserLocalConfigStore\"\n{\n \"Software\" { \"Valve\" { \"Steam\" { \"apps\" {\n"
        "  \"100\" { \"LastPlayed\" \"1700000000\" \"Playtime\" \"5\" }\n"
        "  \"200\" { \"Playtime\" \"5\" }\n"
        " } } } }\n}\n";
    Times r = { 0 };
    CHECK(steam_played(RL(t), time_cb, &r));
    CHECK(r.n == 2 && !strcmp(r.id[0], "100") && r.when[0] == games_time(1700000000) && r.minutes[0] == 5);
    CHECK(!strcmp(r.id[1], "200") && r.when[1] == 0 && r.minutes[1] == 5);
    r.n = 0;
    CHECK(!steam_played(t, sizeof t - 5, time_cb, &r) && r.n == 0);
    CHECK(!steam_played("", 0, time_cb, &r));
}

/* ---- Epic Games ------------------------------------------------------------------------------------------------- */

static bool epic(const char *text, EpicApp *a) {
    size_t n = strlen(text);
    char *b = cut(text, n);
    bool ok = epic_manifest(b, n, a);
    free(b);
    return ok;
}

#define EPIC_BASE "\"AppName\":\"Orchard1\",\"DisplayName\":\"Iron Orchard\",\"InstallLocation\":\"D:\\\\Epic\\\\IronOrchard\""

TEST(epic_items) {
    EpicApp a;
    static const char good[] =
        "{" EPIC_BASE ",\"LaunchExecutable\":\"bin/orchard.exe\",\"InstallSize\":5000000000,"
        "\"CatalogNamespace\":\"ns1\",\"CatalogItemId\":\"item1\",\"MainGameAppName\":\"Orchard1\","
        "\"AppCategories\":[\"public\",\"games\",\"applications\"],\"bIsIncompleteInstall\":false}";
    CHECK(epic(good, &a));
    CHECK(!strcmp(a.id, "Orchard1") && !strcmp(a.name, "Iron Orchard") && !strcmp(a.dir, "D:\\Epic\\IronOrchard"));
    CHECK(a.size == 5000000000u && !strcmp(a.exe, "bin/orchard.exe"));
    CHECK(!strcmp(a.link, "com.epicgames.launcher://apps/ns1%3Aitem1%3AOrchard1?action=launch&silent=true"));
    CHECK(!epic("{" EPIC_BASE ",\"bIsIncompleteInstall\":true}", &a));
    CHECK(!epic("{" EPIC_BASE ",\"MainGameAppName\":\"Other\"}", &a));
    CHECK(!epic("{" EPIC_BASE ",\"AppCategories\":[\"engines\",\"applications\"]}", &a));
    CHECK(epic("{" EPIC_BASE ",\"LaunchExecutable\":\"..\\\\evil.exe\"}", &a) && a.exe[0] == 0);
    CHECK(!epic("{\"AppName\":\"x\",\"DisplayName\":\"X\"}", &a));
    CHECK(!epic("this is not JSON", &a));
    CHECK(!epic("", &a));
    int accepted = 0;
    for (size_t len = 0; len < sizeof good - 1; len++) {
        char *b = cut(good, len);
        if (epic_manifest(b, len, &a)) accepted++;
        free(b);
    }
    CHECK(accepted == 0);
}

/* ---- GOG -------------------------------------------------------------------------------------------------------- */

TEST(gog_infos) {
    GogApp a;
    static const char good[] =
        "{\"gameId\":\"1111\",\"rootGameId\":\"1111\",\"name\":\"Stone Path\",\"playTasks\":["
        "{\"isPrimary\":false,\"path\":\"tool.exe\"},{\"isPrimary\":true,\"path\":\"stone.exe\"}]}";
    static const char dlc[] = "{\"gameId\":\"2222\",\"rootGameId\":\"1111\",\"name\":\"Stone Path: Moss\"}";
    CHECK(gog_info(RL(good), &a) && !a.addon);
    CHECK(!strcmp(a.id, "1111") && !strcmp(a.name, "Stone Path") && !strcmp(a.exe, "stone.exe"));
    CHECK(!gog_info(RL(dlc), &a) && a.addon);
    CHECK(!gog_info(good, sizeof good - 10, &a) && !a.addon);
    int accepted = 0;
    for (size_t len = 0; len < sizeof good - 1; len++) {
        char *b = cut(good, len);
        if (gog_info(b, len, &a)) accepted++;
        free(b);
    }
    CHECK(accepted == 0);
}

/* ---- Xbox ------------------------------------------------------------------------------------------------------- */

/* The bytes of .GamingRoot. Returns the length. */
static size_t gaming_root(unsigned char *out, const char *folder, bool nul) {
    memcpy(out, "RGBX\1\0\0\0", 8);
    size_t n = 8;
    for (const char *c = folder; *c; c++) { out[n++] = (unsigned char)*c; out[n++] = 0; }
    if (nul) { out[n++] = 0; out[n++] = 0; }
    return n;
}

TEST(xbox_roots) {
    unsigned char b[128];
    char out[64];
    size_t n = gaming_root(b, "XboxGames", true);
    CHECK(xbox_gaming_root(b, n, out, sizeof out) && !strcmp(out, "XboxGames"));
    CHECK(!xbox_gaming_root(b, 6, out, sizeof out));
    CHECK(!xbox_gaming_root(b, n, out, 4));
    b[0] = 'X';
    CHECK(!xbox_gaming_root(b, n, out, sizeof out));
    n = gaming_root(b, "XboxGames", false);
    CHECK(!xbox_gaming_root(b, n, out, sizeof out));
    n = gaming_root(b, "..\\x", true);
    CHECK(!xbox_gaming_root(b, n, out, sizeof out));
}

#define PUBLISHER "CN=Microsoft Corporation, O=Microsoft Corporation, L=Redmond, S=Washington, C=US"

static const char xbox_xml[] =
    "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n"
    "<Game configVersion=\"1\">\n"
    "  <!-- <Identity Name=\"Fake.Game\" Publisher=\"CN=Fake\"/> -->\n"
    "  <Identity Name=\"Studio.GlassReef\" Publisher=\"" PUBLISHER "\" Version=\"1.0.0.0\"/>\n"
    "  <ExecutableList><Executable Name=\"reef.exe\" Id=\"Reef\"/></ExecutableList>\n"
    "  <ShellVisuals DefaultDisplayName=\"Glass &amp; Reef\" StoreLogo=\"small.png\" Square150x150Logo=\"mid.png\"\n"
    "                Square480x480Logo=\"big.png\"/>\n"
    "</Game>\n";

TEST(xbox_configs) {
    XboxApp a;
    CHECK(xbox_config(RL(xbox_xml), &a));
    CHECK(!strcmp(a.package, "Studio.GlassReef") && !strcmp(a.name, "Glass & Reef"));
    CHECK(!strcmp(a.app, "Reef") && !strcmp(a.logo, "big.png"));
    CHECK(!strcmp(a.family, "Studio.GlassReef_8wekyb3d8bbwe"));
    static const char res[] =
        "<Game><Identity Name=\"A.B\"/><Executable Name=\"a.exe\"/><ShellVisuals DefaultDisplayName=\"ms-resource:Name\"/></Game>";
    CHECK(xbox_config(RL(res), &a));
    CHECK(a.name[0] == 0 && !strcmp(a.app, "Game") && a.family[0] == 0);
    size_t n = sizeof xbox_xml - 1;
    int accepted = 0;
    for (size_t len = 0; len < n - 1; len++) {   /* n - 1 has all of "</Game>" */
        char *b = cut(xbox_xml, len);
        if (xbox_config(b, len, &a)) accepted++;
        free(b);
    }
    CHECK(accepted == 0);
    char family[160];
    CHECK(xbox_family("Microsoft.WindowsCalculator", PUBLISHER, family, sizeof family));
    CHECK(!strcmp(family, "Microsoft.WindowsCalculator_8wekyb3d8bbwe"));
}

/* ---- the list --------------------------------------------------------------------------------------------------- */

static bool put(GameList *l, GameStore store, const char *id, const char *name, const wchar_t *drive,
                uint64_t size, bool known, uint64_t played, bool offline) {
    Game g = { .store = store, .size = size, .size_known = known, .played = played, .offline = offline };
    g.id = _strdup(id);
    g.name = _strdup(name);
    g.dir = w_dup(drive);
    wcscpy(g.drive, drive);
    return games_add(l, &g);
}

static GameList *sample(void) {
    GameList *l = calloc(1, sizeof *l);
    put(l, GAME_STEAM, "1", "beta Quest", L"D:\\", 100, true, 50, false);
    put(l, GAME_EPIC, "2", "Alpha Road", L"C:\\", 300, true, 0, false);
    put(l, GAME_GOG, "3", "Gamma Isle", L"D:\\", 0, false, 90, false);
    put(l, GAME_XBOX, "4", "Delta Quest", L"E:\\", 900, true, 99, true);
    return l;
}

static bool order_is(const GameList *l, const int *got, int n, const char *ids) {
    if (n != (int)strlen(ids)) return false;
    for (int i = 0; i < n; i++) if (l->v[got[i]].id[0] != ids[i]) return false;
    return true;
}

TEST(list_add_and_copy) {
    GameList *l = sample();
    CHECK(l->n == 4);
    CHECK(!put(l, GAME_STEAM, "1", "Again", L"C:\\", 1, true, 0, false) && l->n == 4);
    CHECK(put(l, GAME_EPIC, "1", "Same id, other store", L"C:\\", 1, true, 0, false) && l->n == 5);
    CHECK(games_find(l, GAME_STEAM, "1") == 0 && games_find(l, GAME_STEAM, "9") == -1);
    l->v[0].picture = _strdup("p.jpg");
    l->v[0].play = w_dup(L"steam://x");
    GameList *c = games_copy(l);
    CHECK(c && c->n == 5);
    CHECK(c->v[0].name != l->v[0].name && c->v[0].dir != l->v[0].dir);
    CHECK(!strcmp(c->v[0].name, "beta Quest") && !strcmp(c->v[0].picture, "p.jpg"));
    CHECK_WSTR(c->v[0].play, L"steam://x");
    CHECK(c->v[3].offline && c->v[3].size == 900);
    games_free(l);
    CHECK(!strcmp(c->v[1].name, "Alpha Road"));
    games_free(c);
}

TEST(list_order) {
    GameList *l = sample();
    int out[8], n;
    n = games_order(l, GAME_SORT_SIZE, NULL, NULL, out);
    CHECK(order_is(l, out, n, "4213"));
    n = games_order(l, GAME_SORT_NAME, "", L"", out);
    CHECK(order_is(l, out, n, "2143"));
    n = games_order(l, GAME_SORT_PLAYED, NULL, NULL, out);
    CHECK(order_is(l, out, n, "4312"));
    n = games_order(l, GAME_SORT_NAME, "quest", NULL, out);
    CHECK(order_is(l, out, n, "14"));
    n = games_order(l, GAME_SORT_NAME, "  QUEST  xbox ", NULL, out);
    CHECK(order_is(l, out, n, "4"));
    n = games_order(l, GAME_SORT_NAME, "epic", NULL, out);
    CHECK(order_is(l, out, n, "2"));
    CHECK(games_order(l, GAME_SORT_NAME, "nothing", NULL, out) == 0);
    n = games_order(l, GAME_SORT_NAME, NULL, L"D:\\", out);
    CHECK(order_is(l, out, n, "13"));
    games_free(l);
}

TEST(list_drives) {
    GameList *l = sample();
    GameDrive d[8];
    CHECK(games_drives(l, d, 8) == 3);
    CHECK_WSTR(d[0].root, L"C:\\");
    CHECK_WSTR(d[1].root, L"D:\\");
    CHECK_WSTR(d[2].root, L"E:\\");
    CHECK(d[0].count == 1 && d[0].bytes == 300 && d[0].unknown == 0 && !d[0].offline);
    CHECK(d[1].count == 2 && d[1].bytes == 100 && d[1].unknown == 1);
    CHECK(d[2].count == 1 && d[2].offline);
    CHECK(games_drives(l, d, 1) == 1);
    games_free(l);
}

TEST(list_home) {
    GameList *l = sample();
    int out[8];
    bool by = false;
    int n = games_home(l, out, 8, &by);
    CHECK(by && order_is(l, out, n, "31"));
    n = games_home(l, out, 1, &by);
    CHECK(order_is(l, out, n, "3"));
    for (int i = 0; i < l->n; i++) if (!l->v[i].offline) l->v[i].played = 0;
    n = games_home(l, out, 8, &by);      /* only an offline game has a time */
    CHECK(!by && order_is(l, out, n, "21"));
    games_free(l);
    CHECK(games_home(NULL, out, 8, &by) == 0 && !by);
}

/* ---- the time --------------------------------------------------------------------------------------------------- */

static uint64_t noon(int year, int month, int day) {
    PlatDate d = { 0 };
    d.year = year; d.month = month; d.day = day; d.hour = 12;
    uint64_t t = 0;
    CHECK(plat_time_from_local(&d, &t));
    return t;
}

TEST(times) {
    CHECK(games_time(0) == 0 && games_time(86400) == 0 && games_time(-5) == 0 && games_time(5000000000ll) == 0);
    CHECK(games_time(1700000000) == 1700000000ull * 10000000ull + 116444736000000000ull);
    uint64_t now = noon(2026, 6, 15);
    char s[64];
    games_played_text(s, sizeof s, 0, now);
    CHECK(!s[0]);
    games_played_text(s, sizeof s, noon(2026, 6, 15), now);
    CHECK(!strcmp(s, "Today"));
    games_played_text(s, sizeof s, noon(2026, 6, 14), now);
    CHECK(!strcmp(s, "Yesterday"));
    games_played_text(s, sizeof s, noon(2026, 6, 10), now);
    CHECK(!strcmp(s, "5 days ago"));
    games_played_text(s, sizeof s, noon(2025, 3, 2), now);
    CHECK(s[0] && !strstr(s, "ago"));
}

/* ---- mods and saved games --------------------------------------------------------------------------------------- */

static const wchar_t *present[8];
static bool fake_exists(const wchar_t *dir) {
    for (int i = 0; i < 8; i++) if (present[i] && !plat_path_cmp(present[i], dir)) return true;
    return false;
}

static void only(const wchar_t *a, const wchar_t *b) {
    memset((void *)present, 0, sizeof present);
    present[0] = a;
    present[1] = b;
}

TEST(folders) {
    GameBases b = { L"C:\\G", L"C:\\U\\Documents", L"C:\\U\\Saved Games", L"C:\\U\\Roaming", L"C:\\U\\Local", L"C:\\U\\LocalLow" };
    wchar_t out[512];
    only(L"C:\\U\\Roaming\\StardewValley\\Saves", L"C:\\G\\Mods");
    CHECK(games_saves_dir("Stardew Valley", &b, fake_exists, out, 512));
    CHECK_WSTR(out, L"C:\\U\\Roaming\\StardewValley\\Saves");
    CHECK(games_mods_dir("Stardew Valley", &b, fake_exists, out, 512));
    CHECK_WSTR(out, L"C:\\G\\Mods");
    only(L"C:\\U\\Roaming\\EldenRing", NULL);
    CHECK(games_saves_dir("ELDEN RING\xE2\x84\xA2", &b, fake_exists, out, 512));
    CHECK_WSTR(out, L"C:\\U\\Roaming\\EldenRing");
    only(L"C:\\G\\BepInEx\\plugins", L"C:\\U\\Saved Games\\Paper Kingdoms Deluxe");
    CHECK(games_mods_dir("Paper Kingdoms: Deluxe", &b, fake_exists, out, 512));
    CHECK_WSTR(out, L"C:\\G\\BepInEx\\plugins");
    CHECK(games_saves_dir("Paper Kingdoms\xC2\xAE: Deluxe", &b, fake_exists, out, 512));
    CHECK_WSTR(out, L"C:\\U\\Saved Games\\Paper Kingdoms Deluxe");
    only(L"C:\\U\\Saved Games\\Tidefall", L"C:\\U\\Documents\\My Games\\Tidefall");
    CHECK(!games_saves_dir("Tidefall", &b, fake_exists, out, 512) && !out[0]);
    only(L"C:\\U\\Local\\Tidefall\\Saved\\SaveGames", NULL);
    CHECK(games_saves_dir("Tidefall", &b, fake_exists, out, 512));
    b.local = L"";
    CHECK(!games_saves_dir("Tidefall", &b, fake_exists, out, 512) && !out[0]);
    b.roaming = NULL;
    only(L"C:\\U\\Roaming\\StardewValley\\Saves", NULL);
    CHECK(!games_saves_dir("Stardew Valley", &b, fake_exists, out, 512));
    only(NULL, NULL);
    CHECK(!games_mods_dir("Tidefall", &b, fake_exists, out, 512) && !out[0]);
}

/* ---- folders with a program --------------------------------------------------------------------------------------- */

static bool title_is(const char *folder, const char *want) {
    char t[256];
    games_title(folder, t, sizeof t);
    if (strcmp(t, want)) printf("  \"%s\" gives \"%s\"\n", folder, t);
    return !strcmp(t, want);
}

TEST(programs) {
    CHECK(title_is("Stone Path", "Stone Path"));
    CHECK(title_is("Stone.Path.v1.2.3-GRP", "Stone Path"));
    CHECK(title_is("Stone_Path_2-GRP", "Stone Path 2"));
    CHECK(title_is("Stone Path [GOG] (v2.1)", "Stone Path"));
    CHECK(title_is("Stone Path v1.04", "Stone Path"));
    CHECK(title_is("Half-Moon", "Half-Moon"));
    CHECK(title_is("S.T.O.N.E.", "S T O N E"));
    CHECK(title_is("[Moss]", "[Moss]"));
    CHECK(title_is("v1 Racer", "v1 Racer"));

    int good = games_program_score("StonePath.exe", 1 << 20, "Stone Path", false);
    CHECK(good > games_program_score("Launcher.exe", 90 << 20, "Stone Path", false));
    CHECK(good > games_program_score("other.exe", 90 << 20, "Stone Path", false));
    CHECK(games_program_score("sp.exe", 1 << 20, "Stone Path", true) > games_program_score("other.exe", 1 << 20, "Stone Path", false));
    CHECK(games_program_score("StoneEditor.exe", 1, "Stone Editor", false) > games_program_score("StoneEditor.exe", 1, "Moss", false));
    CHECK(games_program_score("launcher.exe", 0, "Stone Path", false) >= 0);   /* better than nothing */
    static const char *const never[] = { "unins000.exe", "UnityCrashHandler64.exe", "vc_redist.x64.exe", "DXSETUP.exe", "readme.txt", "game", ".exe",
                                         "build.bat", "CrashReportClient.exe", "UEPrereqSetup_x64.exe", "" };
    for (int i = 0; i < (int)(sizeof never / sizeof never[0]); i++) {
        CHECK(games_program_score(never[i], 1 << 20, "Stone Path", false) == -1);
    }
    CHECK(games_program_score("CrashBandicootNSaneTrilogy.exe", 1 << 20, "Crash Bandicoot - N Sane Trilogy", false) > 0);
    CHECK(games_program_score("CrashReportClient.exe", 1 << 20, "Crash Bandicoot", false) == -1);
    CHECK(games_program_score("UnityCrashHandler64.exe", 1 << 20, "Crash Bandicoot", false) == -1);
    CHECK(games_program_score("start.bat", 100, "Stone Path", false) >= 0 && games_program_score("stonepath.bat", 100, "Stone Path", false) >= 0);
    CHECK(games_part_folder("Win64") && games_part_folder("_CommonRedist") && !games_part_folder("Stone Path"));
    CHECK(games_skip_folder("DirectX") && games_skip_folder("UE_5.4") && !games_skip_folder("bin"));
}

TEST(play_time) {
    char t[64];
    games_time_text(t, sizeof t, 0); CHECK(!t[0]);
    games_time_text(t, sizeof t, 1); CHECK(!strcmp(t, "1 minute"));
    games_time_text(t, sizeof t, 59); CHECK(!strcmp(t, "59 minutes"));
    games_time_text(t, sizeof t, 60); CHECK(!strcmp(t, "1 hour"));
    games_time_text(t, sizeof t, 2521); CHECK(!strcmp(t, "42 hours"));
    wchar_t me[MAX_PATH * 2], dir[MAX_PATH * 2];
    plat_exe_path(me, MAX_PATH * 2);
    CHECK(path_parent(me, dir, MAX_PATH * 2) && plat_proc_runs_in(dir));   /* this test runs there */
    fx_path(dir, L"loose");
    CHECK(!plat_proc_runs_in(dir) && !plat_proc_runs_in(L""));
    CHECK(plat_proc_runs(me) && !plat_proc_runs(dir));                     /* one program, by its full path */

    /* the counter: this test plays the part of the game */
    char key[64];
    uint32_t seconds = 0;
    CHECK(!games_play_take(key, sizeof key, &seconds));
    games_play_every(100);
    path_parent(me, dir, MAX_PATH * 2);
    games_play_start("the game", dir, NULL, NULL);
    fx_path(dir, L"loose");
    games_play_start("not here", dir, NULL, NULL);
    plat_sleep(1800);
    CHECK(games_play_runs("the game") && !games_play_runs("not here"));
    games_play_quit();
    CHECK(games_play_take(key, sizeof key, &seconds) && !strcmp(key, "the game") && seconds >= 1 && seconds <= 3);
    CHECK(!games_play_take(key, sizeof key, &seconds));
}

TEST(choices) {
    char *a = games_choose(NULL, '+', "D:\\Games", NULL, true);
    CHECK(a && !strcmp(a, "+D:\\Games\n"));
    char *b = games_choose(a, '=', "D:\\Games\\Moss", "D:\\Games\\Moss\\m.exe", true);
    CHECK(b && !strcmp(b, "+D:\\Games\n=D:\\Games\\Moss\tD:\\Games\\Moss\\m.exe\n"));
    const char *p = games_choice(b, '=', "D:\\Games\\Moss");
    CHECK(p && !strncmp(p, "D:\\Games\\Moss\\m.exe\n", 21));
    CHECK(games_choice(b, '+', "D:\\Games") && !games_choice(b, '+', "D:\\Game") && !games_choice(b, '-', "D:\\Games"));
    CHECK(!games_choice(b, '+', "D:\\Games\\Moss") && !games_choice(NULL, '+', "D:\\Games") && !games_choice("", '+', "x"));
    char *c = games_choose(b, '=', "D:\\Games\\Moss", "E:\\n.exe", true);   /* a new choice replaces the old one */
    CHECK(c && !strcmp(c, "+D:\\Games\n=D:\\Games\\Moss\tE:\\n.exe\n"));
    char *d = games_choose(c, '+', "D:\\Games", NULL, false);
    CHECK(d && !strcmp(d, "=D:\\Games\\Moss\tE:\\n.exe\n"));
    free(a); free(b); free(c); free(d);
}

/* ---- the scan of a made-up folder ------------------------------------------------------------------------------- */

/* Makes the folder and its parents below the fixture root. */
static void dirs(const wchar_t *rel) {
    wchar_t part[MAX_PATH];
    for (int i = 0; ; i++) {
        if (!rel[i] || rel[i] == FX_SEP[0]) { part[i] = 0; fx_dir(part); }
        if (!rel[i]) break;
        part[i] = rel[i];
    }
}

static void file_at(const wchar_t *rel, const void *data, size_t len) {
    wchar_t p[MAX_PATH * 2];
    fx_path(p, rel);
    HANDLE h = CreateFileW(p, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    CHECK(h != INVALID_HANDLE_VALUE);
    if (h == INVALID_HANDLE_VALUE) return;
    DWORD w;
    WriteFile(h, data, (DWORD)len, &w, NULL);
    CloseHandle(h);
}

static void text_at(const wchar_t *rel, const char *fmt, ...) {
    char t[4096];
    va_list a;
    va_start(a, fmt);
    int n = vsnprintf(t, sizeof t, fmt, a);
    va_end(a);
    file_at(rel, t, (size_t)n);
}

/* A path below the fixture root as VDF and JSON text write it: UTF-8, each backslash twice. */
static void escaped(char *out, size_t cap, const wchar_t *path) {
    char u[MAX_PATH * 4];
    u8_from_w(u, sizeof u, path, -1);
    size_t n = 0;
    for (const char *c = u; *c && n + 3 < cap; c++) {
        if (*c == '\\') out[n++] = '\\';
        out[n++] = *c;
    }
    out[n] = 0;
}

static void steam_game(const wchar_t *lib, const wchar_t *id, const char *name, bool folder) {
    wchar_t rel[MAX_PATH], wname[128];
    w_from_u8(wname, 128, name, -1);
    if (folder) {
        _snwprintf(rel, MAX_PATH, L"%ls\\steamapps\\common\\%ls", lib, wname);
        dirs(rel);
    }
    _snwprintf(rel, MAX_PATH, L"%ls\\steamapps\\appmanifest_%ls.acf", lib, id);
    text_at(rel, "\"AppState\"\n{\n \"appid\" \"%ls\"\n \"name\" \"%s\"\n \"installdir\" \"%s\"\n \"StateFlags\" \"4\"\n"
                 " \"SizeOnDisk\" \"%ls000000\"\n \"LastPlayed\" \"1700000000\"\n}\n", id, name, name, id);
}

/* A drive letter that no drive has, or 0. */
static wchar_t free_drive(void) {
#ifdef _WIN32
    uint32_t mask = plat_drive_mask();
    for (int i = 25; i > 2; i--) if (!(mask & (1u << i))) return (wchar_t)(L'A' + i);
#endif
    return 0;
}

/* The saved games of a Windows game: in the folder of the user, and on Linux in the user folder that Proton makes for the game. */
#ifdef _WIN32
#define SAVES L"User\\Saved Games\\Lantern Harbor"
#else
#define SAVES L"Steam\\steamapps\\compatdata\\100\\pfx\\drive_c\\users\\steamuser\\Saved Games\\Lantern Harbor"
#endif

static void make_world(wchar_t letter) {
    char a[1024], b[1024];
    wchar_t p[MAX_PATH * 2];

    dirs(L"Steam\\steamapps");
    dirs(L"Lib2\\steamapps");
    dirs(L"Steam\\appcache\\librarycache\\200\\0a1b2c");
    dirs(L"Steam\\userdata\\123\\config");
    dirs(L"Steam\\userdata\\123\\300\\remote");
    dirs(L"Lib2\\steamapps\\workshop\\content\\200");
    fx_path(p, L"Steam");
    escaped(a, sizeof a, p);
    fx_path(p, L"Lib2");
    escaped(b, sizeof b, p);
    char extra[64] = "";
    if (letter) snprintf(extra, sizeof extra, " \"2\" { \"path\" \"%c:\\\\SteamLibrary\" }\n", (char)letter);
    text_at(L"Steam\\steamapps\\libraryfolders.vdf",
            "\"libraryfolders\"\n{\n \"0\" { \"path\" \"%s\" }\n \"1\" { \"path\" \"%s\" }\n%s}\n", a, b, extra);
    steam_game(L"Steam", L"100", "Lantern Harbor", true);
    steam_game(L"Lib2", L"200", "Iron Orchard", true);
    steam_game(L"Lib2", L"300", "Tidefall 2", true);
    steam_game(L"Steam", L"500", "Gone Folder", false);
    fx_file(L"Steam\\steamapps\\appmanifest_400.acf", "\"AppState\"\n{\n \"appid\" \"400\"\n \"name\" \"Cut");
    fx_file(L"Steam\\appcache\\librarycache\\100_library_600x900.jpg", "cover");
    fx_file(L"Steam\\appcache\\librarycache\\200\\0a1b2c\\library_600x900.jpg", "cover");
    fx_file(L"Steam\\userdata\\123\\config\\localconfig.vdf",
            "\"UserLocalConfigStore\" { \"Software\" { \"Valve\" { \"Steam\" { \"apps\" {"
            " \"100\" { \"LastPlayed\" \"1760000000\" } } } } } }\n");

    dirs(L"Epic");
    dirs(L"EpicGames\\Orchard\\bin");
    fx_file(L"EpicGames\\Orchard\\bin\\run.exe", "x");
    fx_path(p, L"EpicGames\\Orchard");
    escaped(a, sizeof a, p);
    text_at(L"Epic\\good.item", "{\"AppName\":\"Orch\",\"DisplayName\":\"Copper Orchard\",\"InstallLocation\":\"%s\","
                                "\"LaunchExecutable\":\"bin/run.exe\",\"InstallSize\":2000000}", a);
    fx_file(L"Epic\\damaged.item", "{\"AppName\":\"Bad\",\"DisplayName\":");
    text_at(L"Epic\\addon.item", "{\"AppName\":\"Dlc\",\"DisplayName\":\"Copper Orchard Hats\",\"InstallLocation\":\"%s\","
                                 "\"MainGameAppName\":\"Orch\"}", a);
    if (letter)
        text_at(L"Epic\\away.item", "{\"AppName\":\"Away\",\"DisplayName\":\"Far Meadow\","
                                    "\"InstallLocation\":\"%c:\\\\Games\\\\Meadow\",\"InstallSize\":7}", (char)letter);

    dirs(L"GOG\\Stone Path");
    dirs(L"GOG\\Only Addon");
    fx_file(L"GOG\\Stone Path\\goggame-1111.info",
            "{\"gameId\":\"1111\",\"rootGameId\":\"1111\",\"name\":\"Stone Path\",\"playTasks\":[{\"isPrimary\":true,\"path\":\"stone.exe\"}]}");
    fx_file(L"GOG\\Stone Path\\goggame-2222.info", "{\"gameId\":\"2222\",\"rootGameId\":\"1111\",\"name\":\"Moss\"}");
    fx_file(L"GOG\\Only Addon\\goggame-3333.info", "{\"gameId\":\"3333\",\"rootGameId\":\"1111\",\"name\":\"Fern\"}");
    fx_file(L"GOG\\Stone Path\\stone.exe", "x");

    dirs(L"Galaxy\\storage");
    fx_path(p, L"Galaxy\\storage\\galaxy-2.0.db");
    u8_from_w(a, sizeof a, p, -1);
    sqlite3 *db = NULL;
    CHECK(sqlite3_open(a, &db) == SQLITE_OK);
    CHECK(sqlite3_exec(db, "CREATE TABLE LastPlayedDates(userId INTEGER, gameReleaseKey TEXT, lastPlayedDate TEXT);"
                           "INSERT INTO LastPlayedDates VALUES(1, 'gog_1111', '2026-11-02 18:30:00');"
                           "CREATE TABLE GameTimes(userId INTEGER, releaseKey TEXT, minutesInGame INTEGER);"
                           "INSERT INTO GameTimes VALUES(1, 'gog_1111', 90);", NULL, NULL, NULL) == SQLITE_OK);
    sqlite3_close(db);

    dirs(L"Xbox\\XboxGames\\Glass Reef\\Content");
    unsigned char root[64];
    size_t n = gaming_root(root, "XboxGames", true);
    file_at(L"Xbox\\.GamingRoot", root, n);
    file_at(L"Xbox\\XboxGames\\Glass Reef\\Content\\MicrosoftGame.config", xbox_xml, sizeof xbox_xml - 1);
    fx_file(L"Xbox\\XboxGames\\Glass Reef\\Content\\big.png", "png");

    dirs(SAVES);
}

static const Game *game(const GameList *l, GameStore store, const char *id) {
    int i = games_find(l, store, id);
    return i < 0 ? NULL : &l->v[i];
}

static bool is_path(const wchar_t *got, const wchar_t *rel) {
    wchar_t p[MAX_PATH * 2];
    fx_path(p, rel);
    return got && !plat_path_cmp(got, p);
}

static bool is_path_u8(const char *got, const wchar_t *rel) {
    wchar_t w[MAX_PATH * 2];
    if (!got) return false;
    w_from_u8(w, MAX_PATH * 2, got, -1);
    return is_path(w, rel);
}

static void check_world(const GameList *l, wchar_t letter) {
    CHECK(l && l->n == (letter ? 7 : 6));
    if (!l) return;
    const Game *g = game(l, GAME_STEAM, "100");
    CHECK(g != NULL);
    if (g) {
        CHECK(!strcmp(g->name, "Lantern Harbor") && g->size == 100000000u && g->size_known && !g->offline);
        CHECK(is_path(g->dir, L"Steam\\steamapps\\common\\Lantern Harbor"));
        CHECK(g->played == games_time(1760000000));
        CHECK(is_path_u8(g->picture, L"Steam\\appcache\\librarycache\\100_library_600x900.jpg"));
        CHECK(is_path(g->saves, SAVES));
        CHECK(!g->mods);
        CHECK(g->play && !wcscmp(g->play, L"steam://rungameid/100"));
        CHECK(g->remove && !wcscmp(g->remove, L"steam://uninstall/100"));
        CHECK(g->drive[0] != 0);
    }
    g = game(l, GAME_STEAM, "200");
    CHECK(g != NULL);
    if (g) {
        CHECK(g->played == games_time(1700000000));
        CHECK(is_path(g->dir, L"Lib2\\steamapps\\common\\Iron Orchard"));
        CHECK(is_path_u8(g->picture, L"Steam\\appcache\\librarycache\\200\\0a1b2c\\library_600x900.jpg"));
        CHECK(is_path(g->mods, L"Lib2\\steamapps\\workshop\\content\\200"));
        CHECK(!g->saves);
    }
    g = game(l, GAME_STEAM, "300");
    CHECK(g != NULL);
    if (g) CHECK(is_path(g->saves, L"Steam\\userdata\\123\\300\\remote") && !g->picture);
    CHECK(!game(l, GAME_STEAM, "400") && !game(l, GAME_STEAM, "500"));

    g = game(l, GAME_EPIC, "Orch");
    CHECK(g != NULL);
    if (g) {
        CHECK(!strcmp(g->name, "Copper Orchard") && g->size == 2000000u && g->size_known && !g->offline);
        CHECK(is_path(g->dir, L"EpicGames\\Orchard") && is_path(g->exe, L"EpicGames\\Orchard\\bin\\run.exe"));
        CHECK(g->play && !wcsncmp(g->play, L"com.epicgames.launcher://apps/Orch?", 35));
    }
    CHECK(!game(l, GAME_EPIC, "Bad") && !game(l, GAME_EPIC, "Dlc"));
    if (letter) {
        g = game(l, GAME_EPIC, "Away");
        CHECK(g != NULL);
        if (g) CHECK(g->offline && g->drive[0] == letter && g->size == 7 && !g->mods && !g->saves);
    }

    g = game(l, GAME_GOG, "1111");
    CHECK(g != NULL);
    if (g) {
        CHECK(!strcmp(g->name, "Stone Path") && !g->size_known && g->file_id != 0 && g->minutes == 90);
        CHECK(is_path(g->dir, L"GOG\\Stone Path") && is_path(g->exe, L"GOG\\Stone Path\\stone.exe"));
        CHECK(is_path(g->play, L"GOG\\Stone Path\\stone.exe") && !g->play_args);
        PlatDate d = { 0 };
        d.year = 2026; d.month = 11; d.day = 2; d.hour = 18; d.minute = 30;
        uint64_t when = 0;
        CHECK(plat_time_from_utc(&d, &when) && g->played == when);
    }
    CHECK(!game(l, GAME_GOG, "2222") && !game(l, GAME_GOG, "3333"));

    g = game(l, GAME_XBOX, "Studio.GlassReef");
    CHECK(g != NULL);
    if (g) {
        CHECK(!strcmp(g->name, "Glass & Reef") && !g->size_known && g->file_id != 0);
        CHECK(is_path(g->dir, L"Xbox\\XboxGames\\Glass Reef"));
        CHECK(is_path_u8(g->picture, L"Xbox\\XboxGames\\Glass Reef\\Content\\big.png"));
        /* test-text: off (a link of Windows, not a path) */
        CHECK(g->play && !wcscmp(g->play, L"shell:AppsFolder\\Studio.GlassReef_8wekyb3d8bbwe!Reef"));
        /* test-text: on */
    }
}

static int parts;
static void part_cb(const GameList *l, void *user) { (void)user; if (l->n) parts++; }

TEST(scan) {
    wchar_t letter = free_drive();
    GamesPlaces p;

    wchar_t empty[MAX_PATH * 2];
    fx_dir(L"Empty");
    fx_path(empty, L"Empty");
    games_places_folder(&p, empty);
    GameList *l = games_scan(&p, NULL, NULL, NULL);
    CHECK(l && l->n == 0);
    games_free(l);
    games_places_free(&p);

    make_world(letter);
    games_places_folder(&p, fixture_root);
    CHECK(p.steam[0] && !p.steam[1] && p.gog_games && !p.gog_client);
    l = games_scan(&p, NULL, part_cb, NULL);
    CHECK(parts > 0);
    check_world(l, letter);
    games_free(l);

    volatile long cancel = 1;
    uint64_t t = now_ms();
    l = games_scan(&p, &cancel, NULL, NULL);
    CHECK(l && l->n == 0 && now_ms() - t < 1000);
    games_free(l);
    games_places_free(&p);
}

/* games_quit is the last call: the worker cannot start again after it. */
static void sized(const wchar_t *rel, size_t n) {
    char *z = calloc(1, n);
    file_at(rel, z, n);
    free(z);
}

static const Game *in_folder(const GameList *l, const wchar_t *rel) {
    for (int i = 0; l && i < l->n; i++) if (is_path(l->v[i].dir, rel)) return &l->v[i];
    return NULL;
}

/* Games that no launcher knows: in the usual folders of a drive, and in a folder that the user added. */
TEST(loose) {
    wchar_t root[MAX_PATH * 2], w[MAX_PATH * 2];
    fx_dir(L"loose");
    dirs(L"loose\\Xbox\\Games\\Stone.Path.v1.2-GRP\\_CommonRedist");
    sized(L"loose\\Xbox\\Games\\Stone.Path.v1.2-GRP\\StonePath.exe", 4096);
    sized(L"loose\\Xbox\\Games\\Stone.Path.v1.2-GRP\\setup_tool.exe", 90000);
    sized(L"loose\\Xbox\\Games\\Stone.Path.v1.2-GRP\\unins000.exe", 90000);
    sized(L"loose\\Xbox\\Games\\Stone.Path.v1.2-GRP\\cover.jpg", 10);
    dirs(L"loose\\Xbox\\Games\\Fern Copy\\bin");                       /* a copied GOG folder */
    fx_file(L"loose\\Xbox\\Games\\Fern Copy\\goggame-7.info",
            "{\"gameId\":\"7\",\"rootGameId\":\"7\",\"name\":\"Fern Valley\",\"playTasks\":[{\"isPrimary\":true,\"path\":\"bin\\\\fern.exe\"}]}");
    sized(L"loose\\Xbox\\Games\\Fern Copy\\bin\\fern.exe", 10);
    dirs(L"loose\\Xbox\\Games\\Bad Info");                               /* a damaged .info: the program is enough */
    fx_file(L"loose\\Xbox\\Games\\Bad Info\\goggame-8.info", "{\"gameId\":");
    sized(L"loose\\Xbox\\Games\\Bad Info\\bi.exe", 10);
    dirs(L"loose\\Xbox\\Games\\Deep One\\Deep\\Binaries\\Win64");         /* the layout of the Unreal Engine */
    dirs(L"loose\\Xbox\\Games\\Deep One\\Engine\\Extras\\Redist");
    sized(L"loose\\Xbox\\Games\\Deep One\\Deep\\Binaries\\Win64\\Deep-Win64-Shipping.exe", 10);
    sized(L"loose\\Xbox\\Games\\Deep One\\Engine\\Extras\\Redist\\big.exe", 90000);
    dirs(L"loose\\Xbox\\Games\\Puzzles\\Tiles");                         /* a folder of games */
    dirs(L"loose\\Xbox\\Games\\Puzzles\\Blocks");
    sized(L"loose\\Xbox\\Games\\Puzzles\\Tiles\\tiles.exe", 10);
    sized(L"loose\\Xbox\\Games\\Puzzles\\Blocks\\blocks.exe", 10);
    dirs(L"loose\\Xbox\\Games\\Only Notes");
    fx_file(L"loose\\Xbox\\Games\\Only Notes\\notes.txt", "x");
    dirs(L"loose\\Xbox\\Games\\Launcher");
    sized(L"loose\\Xbox\\Games\\Launcher\\launch.exe", 10);
    dirs(L"loose\\Own\\Solo");
    sized(L"loose\\Own\\Solo\\a.exe", 5000);
    sized(L"loose\\Own\\Solo\\b.exe", 10);
    fx_path(root, L"loose");

    GamesPlaces p;
    games_places_folder(&p, root);
    GameList *l = games_scan(&p, NULL, NULL, NULL);
    CHECK(l && l->n == 6);
    const Game *g = in_folder(l, L"loose\\Xbox\\Games\\Stone.Path.v1.2-GRP");
    CHECK(g != NULL);
    if (g) {
        CHECK(g->store == GAME_FOLDER && g->loose && !strcmp(g->name, "Stone Path") && !g->size_known && g->file_id != 0);
        CHECK(is_path(g->play, L"loose\\Xbox\\Games\\Stone.Path.v1.2-GRP\\StonePath.exe"));
        CHECK(is_path(g->remove, L"loose\\Xbox\\Games\\Stone.Path.v1.2-GRP\\unins000.exe"));
        CHECK(is_path_u8(g->picture, L"loose\\Xbox\\Games\\Stone.Path.v1.2-GRP\\cover.jpg"));
    }
    g = in_folder(l, L"loose\\Xbox\\Games\\Fern Copy");
    CHECK(g && g->store == GAME_GOG && g->loose && !strcmp(g->name, "Fern Valley") && !g->remove && !g->play_args);
    if (g) CHECK(is_path(g->play, L"loose\\Xbox\\Games\\Fern Copy\\bin\\fern.exe"));
    g = in_folder(l, L"loose\\Xbox\\Games\\Bad Info");
    CHECK(g && g->store == GAME_FOLDER && !strcmp(g->name, "Bad Info"));
    g = in_folder(l, L"loose\\Xbox\\Games\\Deep One");
    CHECK(g != NULL);
    if (g) CHECK(is_path(g->play, L"loose\\Xbox\\Games\\Deep One\\Deep\\Binaries\\Win64\\Deep-Win64-Shipping.exe"));
    CHECK(in_folder(l, L"loose\\Xbox\\Games\\Puzzles\\Tiles") && in_folder(l, L"loose\\Xbox\\Games\\Puzzles\\Blocks"));
    games_free(l);

    /* the choices of the user: a folder with one game, a removed game, a different program */
    char own[MAX_PATH * 4], prog[MAX_PATH * 4], gone[MAX_PATH * 4];
    fx_path(w, L"loose\\Own\\Solo");
    u8_from_w(own, sizeof own, w, -1);
    fx_path(w, L"loose\\Own\\Solo\\b.exe");
    u8_from_w(prog, sizeof prog, w, -1);
    fx_path(w, L"loose\\Xbox\\Games\\Puzzles");
    u8_from_w(gone, sizeof gone, w, -1);
    char *a = games_choose(NULL, '+', own, NULL, true), *b = games_choose(a, '-', gone, NULL, true);
    p.choices = games_choose(b, '=', own, prog, true);
    free(a);
    free(b);
    l = games_scan(&p, NULL, NULL, NULL);
    CHECK(l && l->n == 5);
    g = in_folder(l, L"loose\\Own\\Solo");
    CHECK(g && !strcmp(g->name, "Solo") && is_path(g->play, L"loose\\Own\\Solo\\b.exe"));
    CHECK(!in_folder(l, L"loose\\Xbox\\Games\\Puzzles\\Tiles"));
    games_free(l);

    /* the folder above it is a folder of games, and a chosen program that is gone does not matter */
    free(p.choices);
    fx_path(w, L"loose\\Own");
    u8_from_w(gone, sizeof gone, w, -1);
    a = games_choose(NULL, '+', gone, NULL, true);
    p.choices = games_choose(a, '=', own, "Q:\\none.exe", true);
    free(a);
    l = games_scan(&p, NULL, NULL, NULL);
    g = in_folder(l, L"loose\\Own\\Solo");
    CHECK(l && l->n == 7 && g && is_path(g->play, L"loose\\Own\\Solo\\a.exe"));
    games_free(l);

    /* a program that the user added, with a name, a cover and a store item. The "bin" folder is a part of the game */
    char key[MAX_PATH * 4], pic[MAX_PATH * 4];
    dirs(L"loose\\Any\\Odd Place\\bin\\x64");
    sized(L"loose\\Any\\Odd Place\\bin\\x64\\setup_9.exe", 10);
    sized(L"loose\\Any\\mine.png", 10);
    fx_path(w, L"loose\\Any\\Odd Place\\bin\\x64\\setup_9.exe");
    u8_from_w(key, sizeof key, w, -1);
    fx_path(w, L"loose\\Any\\mine.png");
    u8_from_w(pic, sizeof pic, w, -1);
    free(p.choices);
    a = games_choose(NULL, '!', key, "My Own Name", true);
    b = games_choose(a, '@', key, pic, true);
    p.choices = games_choose(b, '$', key, "413150", true);
    free(a);
    free(b);
    l = games_scan(&p, NULL, NULL, NULL);
    g = in_folder(l, L"loose\\Any\\Odd Place");
    CHECK(l && l->n == 7 && g != NULL);
    if (g) {
        char got[MAX_PATH * 4];
        games_key(g, got, sizeof got);
        CHECK(g->manual && g->loose && !strcmp(g->name, "My Own Name") && g->app == 413150 && !strcmp(got, key));
        CHECK(g->own_picture && !strcmp(g->picture, pic));
        CHECK(is_path(g->play, L"loose\\Any\\Odd Place\\bin\\x64\\setup_9.exe"));
    }
    games_free(l);

    /* a different name for a game that the scan found */
    free(p.choices);
    fx_path(w, L"loose\\Xbox\\Games\\Bad Info");
    u8_from_w(key, sizeof key, w, -1);
    p.choices = games_choose(NULL, '#', key, "Good Name", true);
    l = games_scan(&p, NULL, NULL, NULL);
    g = in_folder(l, L"loose\\Xbox\\Games\\Bad Info");
    CHECK(g && !strcmp(g->name, "Good Name"));
    games_free(l);
    free(p.choices);

    /* a program in Documents: the other files there, and the uninstaller, are not of the game */
    dirs(L"loose\\User\\Documents\\game");
    dirs(L"loose\\User\\Documents\\Saves");
    dirs(L"loose\\User\\Documents\\Mods");
    sized(L"loose\\User\\Documents\\unins000.exe", 90000);
    sized(L"loose\\User\\Documents\\game\\solo.exe", 77);
    sized(L"loose\\User\\Documents\\single.exe", 55);
    fx_path(w, L"loose\\User\\Documents\\single.exe");
    u8_from_w(key, sizeof key, w, -1);
    a = games_choose(NULL, '!', key, "Single", true);
    fx_path(w, L"loose\\User\\Documents\\game\\solo.exe");
    u8_from_w(key, sizeof key, w, -1);
    p.choices = games_choose(a, '!', key, "Second", true);
    free(a);
    l = games_scan(&p, NULL, NULL, NULL);
    g = in_folder(l, L"loose\\User\\Documents");
    CHECK(g && g->size_known && g->size == 55 && !g->remove && !g->mods && !g->saves);
    CHECK(in_folder(l, L"loose\\User\\Documents\\game") != NULL);
    games_free(l);
    games_places_free(&p);
}

TEST(worker) {
    games_start(fixture_root, NULL, NULL);
    uint64_t t = now_ms();
    while (games_running() && now_ms() - t < 30000) plat_sleep(10);
    CHECK(!games_running());
    GameList *l = games_take();
    check_world(l, free_drive());
    games_free(l);
    CHECK(!games_take());
    games_quit();
    CHECK(!games_running());
}

int main(void) {
    fx_begin(L"games");
    RUN(libraries);
    RUN(manifests);
    RUN(manifest_cut);
    RUN(played);
    RUN(epic_items);
    RUN(gog_infos);
    RUN(xbox_roots);
    RUN(xbox_configs);
    RUN(list_add_and_copy);
    RUN(list_order);
    RUN(list_drives);
    RUN(list_home);
    RUN(times);
    RUN(folders);
    RUN(scan);
    RUN(programs);
    RUN(choices);
    RUN(play_time);
    RUN(loose);
    RUN(worker);
    fx_end();
    return TEST_EXIT();
}
