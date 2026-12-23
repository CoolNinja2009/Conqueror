/* test_games_online.c: the covers and details of games (src/games_online.h). All games are made up.
 * The test sends no request: it tests the rules with made-up answers, and the thread with the setting off (cache only).
 * test-text: as it is (the backslashes are JSON, not paths) */
#include "test.h"
#include "games_online.h"
#include "util.h"
#include "plat/plat.h"

#include <stdlib.h>

#define RL(s) (s), (sizeof(s) - 1)

/* A copy with the exact length, so that a memory checker sees a read after the end. */
static char *cut(const char *s, size_t n) {
    char *b = malloc(n ? n : 1);
    memcpy(b, s, n);
    return b;
}

static bool plain_is(const char *name, const char *want) {
    char out[256];
    int n = games_online_plain(name, out, sizeof out);
    return !strcmp(out, want) && n == (int)strlen(want);
}

TEST(plain_names) {
    CHECK(plain_is("Tom's Game(tm) II", "tomsgameii"));
    CHECK(plain_is("Tom's Game\xE2\x84\xA2 II\xC2\xAE \xC2\xA9", "tomsgameii"));
    CHECK(plain_is("  THE-Lamp: 2 ", "thelamp2"));
    CHECK(plain_is("Tom\xE2\x80\x99s Game \xE2\x80\x93 II", "tomsgameii"));   /* the apostrophe and the dash of typography */
    CHECK(plain_is("Caf\xC3\xA9 Run", "caf\xC3\xA9run"));
    CHECK(plain_is("", "") && plain_is(" -:! ", ""));
    CHECK(plain_is("x\xE2", "x\xE2"));   /* a cut character */
    char tiny[5];
    CHECK(games_online_plain("abc\xC3\xA9z", tiny, sizeof tiny) == 3 && !strcmp(tiny, "abc"));
    CHECK(games_online_plain("abc", tiny, 0) == 0);
}

static int pick(const char *name, const char *a, const char *b) {
    GameHit h[2] = { { 1, "" }, { 2, "" } };
    snprintf(h[0].name, sizeof h[0].name, "%s", a);
    snprintf(h[1].name, sizeof h[1].name, "%s", b);
    return games_online_pick(name, h, 2);
}

TEST(picks) {
    CHECK(pick("Lantern Harbor", "Lantern Harbor II", "LANTERN HARBOR\xE2\x84\xA2") == 1);
    CHECK(pick("Lantern Harbor", "Lantern Harbor Definitive Edition", "Lantern Harbor") == 1);   /* the same name first */
    CHECK(pick("Lantern Harbor", "Lantern Harbor 2", "Lantern Harbor: Game of the Year Edition") == 1);
    CHECK(pick("Lantern Harbor", "Lantern Harbor GOTY", "Lantern Harbor Remastered") == 0);
    CHECK(pick("Lantern Harbor - Enhanced Edition", "Lantern", "Lantern Harbor") == 1);
    static const char *const editions[] = { "Definitive Edition", "Complete Edition", "Deluxe Edition", "Special Edition" };
    for (int i = 0; i < countof(editions); i++) {
        char with[200];
        snprintf(with, sizeof with, "Kite %s", editions[i]);
        CHECK(pick("Kite", with, "Other") == 0 && pick(with, "Other", "Kite") == 1);
    }
    CHECK(pick("Lantern", "Lantern Harbor", "Lantern Soundtrack") == -1);
    CHECK(pick("", "", "x") == -1);
    CHECK(games_online_pick("Kite", NULL, 0) == -1);
}

TEST(addresses) {
    char url[1024];
    CHECK(games_online_search_url("Tom & Jerry: 100%", url, sizeof url));
    CHECK(!strcmp(url, "https://store.steampowered.com/api/storesearch/?term=Tom%20%26%20Jerry%3A%20100%25&l=english&cc=US"));
    CHECK(!games_online_search_url("", url, sizeof url) && !games_online_search_url(" ?! ", url, sizeof url));
    CHECK(!games_online_search_url("Kite", url, 40) && !games_online_search_url("Kite", url, 0));
    CHECK(games_online_item_url(4294967295u, url, sizeof url));
    CHECK(!strncmp(url, "https://api.steampowered.com/IStoreBrowseService/GetItems/v1/?input_json=%7B%22ids%22", 85));
    CHECK(strstr(url, "%22appid%22%3A4294967295%7D") && strstr(url, "include_release%22%3Atrue%7D%7D") && !strchr(url, '{'));
    CHECK(!games_online_item_url(0, url, sizeof url) && !games_online_item_url(5, url, 100));
}

static int search(const char *json, size_t len, const char *name, GameHit *out, int max) {
    char *b = cut(json, len);
    int n = games_online_read_search(b, len, name, out, max);
    free(b);
    return n;
}

TEST(search_answers) {
    static const char json[] =
        "{\"total\":6,\"items\":["
        "{\"type\":\"app\",\"name\":\"Kite\\nWorks\\t\",\"id\":100},"
        "{\"type\":\"app\",\"name\":\"Kite Works Soundtrack\",\"id\":101},"
        "{\"type\":\"app\",\"name\":\"Kite Works - OST\",\"id\":102},"
        "{\"type\":\"sub\",\"name\":\"Kite Bundle\",\"id\":103},"
        "{\"type\":\"app\",\"name\":\"No Number\"},"
        "{\"type\":\"app\",\"name\":\"Ghost Kite\",\"id\":104}]}";
    GameHit h[8];
    CHECK(search(RL(json), "Kite Works", h, 8) == 2);
    CHECK(h[0].app == 100 && !strcmp(h[0].name, "Kite Works") && h[1].app == 104);
    CHECK(search(RL(json), "kite works soundtrack", h, 8) == 3 && h[1].app == 101);
    CHECK(search(RL(json), "kite ost", h, 8) == 3 && h[1].app == 102);
    CHECK(search(RL(json), "Kite", h, 1) == 1);
    CHECK(search(RL("{\"total\":0,\"items\":[]}"), "x", h, 8) == 0);
    for (size_t n = 0; n < sizeof json - 1; n++) CHECK(search(json, n, "x", h, 8) == -1);
    CHECK(search(RL("{\"items\":{}}"), "x", h, 8) == -1);
    CHECK(search(RL("[1,2]"), "x", h, 8) == -1);
    CHECK(search(RL("<html>busy</html>"), "x", h, 8) == -1);
}

static const char item[] =
    "{\"response\":{\"store_items\":[{\"id\":100,\"appid\":100,\"success\":1,\"name\":\"Kite Works\",\"basic_info\":{"
    "\"short_description\":\"Fly &amp; build.\\r\\nIt&#39;s &quot;fun&quot; &lt;now&gt; &amp;lt; &x\","
    "\"developers\":[{\"name\":\"Made Up Studio\"},{\"name\":\"Two\"}],\"publishers\":[{\"name\":\"P\"}]},"
    "\"release\":{\"steam_release_date\":1456509578},"
    "\"assets\":{\"asset_url_format\":\"steam/apps/100/${FILENAME}?t=17\",\"library_capsule\":\"ab12/library_600x900.jpg\","
    "\"header\":\"header.jpg\"}}]}}";

static bool read_item(const char *json, size_t len, uint32_t app, GameFacts *f, char *cover, size_t cap) {
    char *b = cut(json, len);
    bool ok = games_online_read_item(b, len, app, f, cover, cap);
    free(b);
    return ok;
}

static bool item_with_assets(const char *format, const char *file, char *cover, size_t cap) {
    char json[1024];
    GameFacts f;
    int n = snprintf(json, sizeof json, "{\"response\":{\"store_items\":[{\"appid\":7,\"success\":1,\"name\":\"N\","
                     "\"assets\":{\"asset_url_format\":\"%s\",\"library_capsule\":\"%s\",\"header\":\"header.jpg\"}}]}}", format, file);
    return read_item(json, (size_t)n, 7, &f, cover, cap);
}

TEST(item_answers) {
    GameFacts f;
    char cover[600];
    CHECK(read_item(RL(item), 100, &f, cover, sizeof cover));
    CHECK(f.app == 100 && f.year == 2016 && !strcmp(f.name, "Kite Works") && !strcmp(f.developer, "Made Up Studio"));
    CHECK(!strcmp(f.about, "Fly & build.  It's \"fun\" <now> &lt; &x"));
    CHECK(!strcmp(cover, "https://shared.akamai.steamstatic.com/store_item_assets/steam/apps/100/ab12/library_600x900.jpg?t=17"));
    CHECK(!read_item(RL(item), 101, &f, cover, sizeof cover) && !cover[0] && !f.app);
    for (size_t n = 0; n < sizeof item - 1; n++) CHECK(!read_item(item, n, 100, &f, cover, sizeof cover));
    CHECK(!read_item(RL("{}"), 100, &f, cover, sizeof cover));
    CHECK(!read_item(RL("{\"response\":{}}"), 100, &f, cover, sizeof cover));
    CHECK(!read_item(RL("{\"response\":{\"store_items\":[{\"appid\":100,\"success\":9,\"name\":\"x\"}]}}"), 100, &f, cover, 600));
    CHECK(read_item(RL("{\"response\":{\"store_items\":[{\"appid\":100,\"success\":1,\"name\":\"x\"}]}}"), 100, &f, cover, 600));
    CHECK(f.year == 0 && !f.developer[0] && !f.about[0] && !cover[0]);

    CHECK(item_with_assets("a/${FILENAME}", "c.jpg", cover, sizeof cover) && cover[0]);
    static const char *const bad[][2] = {
        { "a/${FILENAME}", "../c.jpg" }, { "a/${FILENAME}", "/c.jpg" }, { "a/${FILENAME}", "http://x/c.jpg" },
        { "/a/${FILENAME}", "c.jpg" }, { "https://x/${FILENAME}", "c.jpg" }, { "a/../${FILENAME}", "c.jpg" },
        { "a/${FILENAME}", "a b.jpg" }, { "a/${FILENAME}", "a\\\\b.jpg" }, { "a/c.jpg", "c.jpg" }, { "a/${FILENAME}", "" } };
    for (int i = 0; i < countof(bad); i++) CHECK(item_with_assets(bad[i][0], bad[i][1], cover, sizeof cover) && !cover[0]);
    CHECK(item_with_assets("a/${FILENAME}", "c.jpg", cover, 20) && !cover[0]);

    /* a long text is cut between two characters */
    static char json[4096];
    size_t n = (size_t)snprintf(json, sizeof json, "{\"response\":{\"store_items\":[{\"appid\":7,\"success\":1,\"name\":\"N\","
                                "\"basic_info\":{\"short_description\":\"");
    for (int i = 0; i < 1000; i++) { memcpy(json + n, "\xC3\xA9", 2); n += 2; }
    n += (size_t)snprintf(json + n, sizeof json - n, "\"}}]}}");
    CHECK(read_item(json, n, 7, &f, cover, sizeof cover) && strlen(f.about) == 1198);
}

/* ---- the thread, with the setting off --------------------------------------------------------------------------- */

/* The hash in the name of a name record (FNV-1a of the plain name). */
static unsigned long long name_hash(const char *s) {
    unsigned long long h = 0xCBF29CE484222325ull;
    for (; *s; s++) h = (h ^ (unsigned char)*s) * 0x100000001B3ull;
    return h;
}

static bool wait_for(const char *key, const char *name, uint32_t app, bool facts, GameFacts *f, char *cover, bool want_cover) {
    for (int i = 0; i < 300; i++) {
        if (games_online_get(key, name, app, facts, f, cover, 2048) && (!want_cover || cover[0])) return true;
        plat_sleep(10);
    }
    return false;
}

TEST(cache_only) {
    wchar_t leaf[64];
    fx_dir(L"games");
    swprintf(leaf, 64, L"games" FX_SEP L"s-%016llx.txt", name_hash("kiteworks"));
    fx_file(leaf, "100 1\n");
    fx_file(L"games" FX_SEP L"a-100.txt", "Kite Works\nMade Up Studio\n2016\nFly and build.\n");
    fx_file(L"games" FX_SEP L"a-100.jpg", "\xFF\xD8\xFF picture");
    fx_file(L"games" FX_SEP L"a-200.txt", "Other\n\n0\n\n");
    fx_file(L"games" FX_SEP L"a-300.jpg", "\xFF\xD8\xFF picture");
    fx_file(L"games" FX_SEP L"a-400.txt", "Cut\nrecord");

    wchar_t dir[1024];
    fx_path(dir, L"games");
    GameFacts f;
    char cover[2048];
    CHECK(!games_online_get("k", "Kite Works", 0, true, &f, cover, sizeof cover));   /* not started */
    games_online_set_enabled(false);
    games_online_start(dir, NULL);

    CHECK(wait_for("k", "Kite Works\xE2\x84\xA2", 0, true, &f, cover, true));
    CHECK(f.app == 100 && f.year == 2016 && !strcmp(f.developer, "Made Up Studio") && !strcmp(f.about, "Fly and build."));
    CHECK(strstr(cover, "a-100.jpg") != NULL);
    char tiny[4] = "zzz";
    CHECK(games_online_get("k", "Kite Works\xE2\x84\xA2", 0, false, NULL, tiny, sizeof tiny) && !tiny[0]);

    /* another item for the same key starts again */
    CHECK(wait_for("k", "Kite Works", 200, false, &f, cover, false));
    CHECK(f.app == 200 && !strcmp(f.name, "Other") && !cover[0]);
    CHECK(wait_for("three", "Three", 300, true, &f, cover, true));
    CHECK(f.app == 300 && !f.name[0] && strstr(cover, "a-300.jpg"));

    /* no record: nothing is known, and nothing is sent */
    CHECK(!games_online_get("four", "Four", 400, true, &f, cover, sizeof cover));
    CHECK(!games_online_get("none", "Not In The Cache", 0, true, &f, cover, sizeof cover));
    for (int i = 0; i < 100; i++) {   /* many games */
        char key[32];
        snprintf(key, sizeof key, "many-%d", i);
        games_online_get(key, key, 0, i & 1, &f, cover, sizeof cover);
    }
    CHECK(wait_for("last", "Kite Works", 0, true, &f, cover, true));   /* the games that wait do not stop the cache */
    CHECK(!games_online_get("four", "Four", 400, true, &f, cover, sizeof cover) && !f.app && !cover[0]);

    int state = -1;
    GameHit hits[4];
    CHECK(games_online_results(hits, 4, &state) == 0 && state == 0);
    games_online_search("Kite");
    CHECK(games_online_results(hits, 4, &state) == 0 && state == 3);
    games_online_search("");
    CHECK(games_online_results(hits, 4, &state) == 0 && state == 0);

    uint64_t before = plat_ticks_ms();
    games_online_quit();
    CHECK(plat_ticks_ms() - before < 2000);
    games_online_quit();
    CHECK(!games_online_get("k", "Kite Works", 0, true, &f, cover, sizeof cover));
    games_online_start(dir, NULL);   /* a second start */
    CHECK(wait_for("k", "Kite Works", 0, true, &f, cover, true));
    games_online_quit();
}

int main(void) {
    fx_begin(L"games-online");
    RUN(plain_names);
    RUN(picks);
    RUN(addresses);
    RUN(search_answers);
    RUN(item_answers);
    RUN(cache_only);
    fx_end();
    return TEST_EXIT();
}
