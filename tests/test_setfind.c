/* The search of Settings (setfind.c). */
#include "test.h"
#include "setfind.h"

static int s(const char *q, const char *title) { return setfind_score(q, title, "Shows it at the next start.", "Liquid glass", "Appearance"); }

TEST(words) {
    CHECK(s("motion", "Motion") > 0 && s("MOT", "Motion") > 0 && s("  motion  ", "Motion") > 0);
    CHECK(s("dark light", "Dark or light") > 0 && s("light dark", "Dark or light") > 0);
    CHECK(!s("dark purple", "Dark or light") && !s("", "Motion") && !s("   ", "Motion"));
    CHECK(s("glass", "Motion") > 0 && s("appearance", "Motion") > 0 && s("next", "Motion") > 0);      /* group, page and help */
    CHECK(!s("ot", "Motion") && s("tion", "Motion") > 0 && !s("ext", "Motion"));                      /* parts of words */
    CHECK(setfind_score("motion", "Motion", NULL, NULL, NULL) > 0 && !setfind_score("glass", "Motion", NULL, NULL, NULL));
    CHECK(setfind_score("\xC3\xBC", "\xC3\xBC" "ber", NULL, NULL, NULL) > 0);
}

TEST(order) {
    CHECK(s("start", "Start with two panes") > s("start", "Fast start"));
    CHECK(s("start", "Fast start") > s("start", "Restarts") && s("start", "Restarts") > s("start", "Motion"));
    CHECK(s("glass", "Glass") > s("glass", "Background updates"));
}

TEST(other_words) {
    CHECK(s("night", "Dark or light") > 0 && s("colour", "Accent color") > 0 && s("animations", "Motion") > 0 && s("font", "Text size") > 0);
    CHECK(s("gpu", "Graphics card") > 0 && s("igpu", "Graphics card") > 0);
    CHECK(s("dark", "Dark or light") > s("night", "Dark or light"));
    CHECK(!setfind_score("night", "Motion", NULL, NULL, NULL));
}

TEST(long_text) {
    char q[4000];
    memset(q, 'a', sizeof q - 1);
    q[sizeof q - 1] = 0;
    CHECK(!s(q, "Motion"));
}

int main(void) { RUN(words); RUN(order); RUN(other_words); RUN(long_text); return TEST_EXIT(); }
