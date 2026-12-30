/* test-text: as it is. The theme file: read, checks, write (theme.c), and the themes in the program. */
#include "test.h"
#include "theme.h"
#include "themes_builtin.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK_MSG(c, ...) do { if (!(c)) printf(__VA_ARGS__), printf("\n"); CHECK(c); } while (0)

static Theme t;
static ThemeIssues is;
static bool parse(const char *s) { return theme_parse(s, strlen(s), &t, &is); }
static bool issue_at(const char *where, bool error) {
    for (int i = 0; i < is.count; i++) if (!strcmp(is.at[i].where, where) && is.at[i].error == error) return true;
    return false;
}

TEST(small_theme) {
    CHECK(parse("{\"conqueror_theme\":1,\"name\":\"My Blue!\",\"colors\":{\"accent\":\"#38f\"}}"));
    CHECK(is.count == 0);
    CHECK(!strcmp(t.id, "my-blue"));
    CHECK(t.base == THEME_LIQUID && t.mode == THEME_MODE_ANY);
    const ThemeColour *c = theme_colour(&t, TC_ACCENT, true);
    CHECK(c && c->r == 0x33 && c->g == 0x88 && c->b == 0xFF && c->a == 255);
    CHECK(theme_colour(&t, TC_TEXT, true) == NULL);
    CHECK(t.part[TP_SIDEBAR] == -1 && !t.has_num[TN_ROW]);
}

TEST(modes) {
    CHECK(parse("{\"conqueror_theme\":1,\"name\":\"A\",\"id\":\"aa\",\"colors\":{\"text\":\"#111111\"},\"dark\":{\"text\":\"#EEEEEE80\"}}"));
    CHECK(theme_colour(&t, TC_TEXT, true)->r == 0xEE && theme_colour(&t, TC_TEXT, true)->a == 0x80);
    CHECK(theme_colour(&t, TC_TEXT, false)->r == 0x11);
}

TEST(errors) {
    CHECK(!parse("") && is.errors == 1);
    CHECK(!parse("[1]"));
    CHECK(!parse("{\"name\":\"A\"}") && issue_at("conqueror_theme", true));
    CHECK(!parse("{\"conqueror_theme\":2,\"name\":\"A\"}") && issue_at("conqueror_theme", true));
    CHECK(!parse("{\"conqueror_theme\":1}") && issue_at("name", true));
    CHECK(!parse("{\"conqueror_theme\":1,\"name\":\"A\",\"colors\":{\"text\":\"red\"}}") && issue_at("colors.text", true));
    CHECK(!parse("{\"conqueror_theme\":1,\"name\":\"A\",\"colors\":[]}") && issue_at("colors", true));
    CHECK(!parse("{\"conqueror_theme\":1,\"name\":\"A\",\"sizes\":{\"row_height\":900}}") && issue_at("sizes.row_height", true));
    CHECK(!parse("{\"conqueror_theme\":1,\"name\":\"A\",\"sizes\":{\"row_height\":\"30\"}}") && issue_at("sizes.row_height", true));
    CHECK(!parse("{\"conqueror_theme\":1,\"name\":\"A\",\"parts\":{\"dock\":\"top\"}}") && issue_at("parts.dock", true));
    CHECK(!parse("{\"conqueror_theme\":1,\"name\":\"A\",\"parts\":{\"backdrop\":\"gradient\"}}") && issue_at("parts.backdrop", true));
    CHECK(!parse("{\"conqueror_theme\":1,\"name\":\"A\",\"gradient\":[\"#fff\"]}") && issue_at("gradient", true));
    CHECK(!parse("{\"conqueror_theme\":1,\"name\":\"A\",\"id\":\"..\\\\evil\"}") && issue_at("id", true));
    CHECK(!parse("{\"conqueror_theme\":1,\"name\":\"A\",\"id\":\"nul\"}") && issue_at("id", true));
    CHECK(!parse("{\"conqueror_theme\":1,\"name\":\"A\",\"fonts\":{\"text\":\"..\\\\a.ttf\"}}") && issue_at("fonts", true));
    CHECK(!parse("{\"conqueror_theme\":1,\"name\":\"A\",\"icons\":{\"folder\":\"0041\"}}") && issue_at("icons.folder", true));
    CHECK(!parse("{\"conqueror_theme\":1,\"name\":\"a\\nb\"}") && issue_at("name", true));
}

TEST(warnings) {   /* an unknown name does not stop a theme: a later version can have it */
    CHECK(parse("{\"conqueror_theme\":1,\"name\":\"Ab\",\"sound\":1,\"colors\":{\"sky\":\"#fff\"},\"parts\":{\"wheel\":\"x\"},\"base\":\"normal\"}"));
    CHECK(is.count == 3 && is.errors == 0 && issue_at("sound", false) && issue_at("colors.sky", false));
    CHECK(parse("{\"conqueror_theme\":1,\"name\":\"Ab\",\"base\":\"normal\",\"parts\":{\"dock\":\"short\",\"sidebar\":\"right\"}}"));
    CHECK(is.count == 1 && issue_at("parts.dock", false));
}

TEST(names) {
    char id[THEME_ID_MAX];
    theme_id_from_name("  Hello -- World 2  ", id, sizeof id); CHECK(!strcmp(id, "hello-world-2"));
    theme_id_from_name("\xE6\x97\xA5\xE6\x9C\xAC", id, sizeof id); CHECK(!strcmp(id, "theme"));
    theme_id_from_name("CON", id, sizeof id); CHECK(!strcmp(id, "theme"));
    theme_id_from_name("aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa", id, sizeof id); CHECK(theme_id_ok(id));
    char w[32];
    CHECK(theme_part_choice(TP_DOCK, 2, w, sizeof w) == 3 && !strcmp(w, "hide"));
}

TEST(round_trip) {
    static char a[THEME_FILE_MAX], b[THEME_FILE_MAX];
    for (size_t i = 0; i < sizeof builtin_themes / sizeof *builtin_themes; i++) {
        CHECK_MSG(theme_parse(builtin_themes[i].text, builtin_themes[i].len, &t, &is), "%s: %s %s", builtin_themes[i].id, is.at[0].where, is.at[0].text);
        CHECK_MSG(is.count == 0, "%s: %s %s", builtin_themes[i].id, is.at[0].where, is.at[0].text);
        CHECK(!strcmp(t.id, builtin_themes[i].id));
        CHECK(theme_write(&t, a, sizeof a));
        CHECK(parse(a) && theme_write(&t, b, sizeof b) && !strcmp(a, b));
        CHECK(!theme_write(&t, b, 100));
    }
    CHECK(parse("{\"conqueror_theme\":1,\"name\":\"q \\\" \\\\ q\",\"icons\":{\"folder\":\"e8d5\"},\"fonts\":{\"text\":\"arial.ttf\"}}"));
    CHECK(theme_write(&t, a, sizeof a) && parse(a) && !strcmp(t.name, "q \" \\ q") && t.icons == 1 && t.icon[0].to == 0xE8D5);
    CHECK(!strcmp(t.text_font, "arial.ttf"));
}

TEST(damage) {   /* a cut or changed file never crashes the reader */
    const char *src = builtin_themes[0].text;
    size_t n = builtin_themes[0].len;
    char *copy = malloc(n + 1);
    for (size_t i = 0; i < n; i++) { memcpy(copy, src, n); theme_parse(copy, i, &t, &is); copy[i] ^= 0x15; theme_parse(copy, n, &t, &is); }
    free(copy);
    CHECK(true);
}

TEST(contrast) {
    ThemeColour black = { 0, 0, 0, 255 }, white = { 255, 255, 255, 255 }, half = { 0, 0, 0, 0 };
    CHECK(theme_contrast(black, white, black) > 20.9);
    CHECK(theme_contrast(white, white, black) < 1.01);
    CHECK(theme_contrast(half, white, black) < 1.01);
    CHECK(theme_contrast(white, half, black) > 20.9);
}

TEST(schema) {   /* the schema of the SDK has each name */
    FILE *f = fopen(THEME_SCHEMA, "rb");
    CHECK(f != NULL);
    if (!f) return;
    static char text[128 * 1024];
    text[fread(text, 1, sizeof text - 1, f)] = 0;
    fclose(f);
#define X(id, name, ...) CHECK(strstr(text, "\"" name "\": {") != NULL);
    THEME_COLOURS(X) THEME_NUMBERS(X) THEME_PARTS(X)
#undef X
}

TEST(new_parts) {     /* the names that Ink brought, and which of them do nothing with the base normal */
    CHECK(parse("{\"conqueror_theme\":1,\"name\":\"A\",\"sizes\":{\"corner_limit\":0},\"parts\":{\"surfaces\":\"sheet\",\"file_icons\":\"lines\","
                "\"size_lines\":\"show\",\"drawing\":\"processor\"}}"));
    CHECK(is.count == 0);
    CHECK(t.part[TP_SURFACES] == 1 && t.part[TP_FILE_ICONS] == 1 && t.part[TP_SIZE_LINES] == 1 && t.part[TP_DRAWING] == 1);
    CHECK(t.has_num[TN_CORNERS] && t.num[TN_CORNERS] == 0);       /* 0 is a limit. Only a missing value is none */
    CHECK(parse("{\"conqueror_theme\":1,\"name\":\"A\",\"base\":\"normal\",\"parts\":{\"surfaces\":\"sheet\",\"drawing\":\"processor\"}}"));
    CHECK(is.count == 1 && issue_at("parts.surfaces", false));
    CHECK(!t.has_num[TN_CORNERS] && t.part[TP_FILE_ICONS] == -1);
}

TEST(error_after_warnings) {       /* the list is full of warnings: the error still shows */
    char text[2000] = "{\"conqueror_theme\":1,\"name\":\"A\",\"colors\":{";
    for (int i = 0; i < 40; i++) sprintf(text + strlen(text), "\"unknown%d\":\"#fff\",", i);
    strcat(text, "\"text\":\"red\"}}");
    CHECK(!parse(text));
    CHECK(is.errors == 1 && issue_at("colors.text", true));
}

TEST(builtin) {       /* each theme in the program is correct */
    bool ink = false;
    for (int i = 0; i < (int)(sizeof builtin_themes / sizeof *builtin_themes); i++) {
        CHECK_MSG(theme_parse(builtin_themes[i].text, builtin_themes[i].len, &t, &is) && !is.count, "%s: %s", builtin_themes[i].id,
                  is.count ? is.at[0].text : "");
        CHECK(!strcmp(t.id, builtin_themes[i].id));
        if (strcmp(t.id, "ink")) { CHECK(t.part[TP_DRAWING] != 1); continue; }
        ink = true;
        CHECK(t.mode == THEME_MODE_ANY && t.part[TP_DRAWING] == 1 && t.part[TP_BACKDROP] == 2);
        CHECK(theme_colour(&t, TC_ACCENT, true) == NULL && theme_colour(&t, TC_ACCENT, false) == NULL);     /* the one of Windows */
        for (int dark = 0; dark < 2; dark++) {
            ThemeColour window = *theme_colour(&t, TC_WINDOW, dark);
            CHECK(theme_contrast(*theme_colour(&t, TC_TEXT, dark), window, window) > 12);
            CHECK(theme_contrast(*theme_colour(&t, TC_MUTED, dark), window, window) > 5);
            CHECK(theme_contrast(*theme_colour(&t, TC_FAINT, dark), window, window) > 3);      /* also the size lines */
        }
    }
    CHECK(ink);
}

int main(void) {
    RUN(small_theme); RUN(modes); RUN(errors); RUN(warnings); RUN(error_after_warnings); RUN(names); RUN(round_trip); RUN(damage); RUN(contrast); RUN(schema); RUN(new_parts); RUN(builtin);
    return TEST_EXIT();
}
