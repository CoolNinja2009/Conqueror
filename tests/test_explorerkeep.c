/* test_explorerkeep.c: the rules of the memory keeper of File Explorer (explorerkeep.h), with made-up facts and times. */
#include "test.h"

#include "explorerkeep.h"

#include <stdlib.h>
#include <string.h>

#define MB (1024ull * 1024)

static KeepFacts good(void) { return (KeepFacts){ .screen_free = true, .away = true, .age = 7200, .since_restart = -1 }; }

TEST(safe_time) {
    KeepFacts f = good();
    CHECK(keep_safe(&f, false) == KEEP_SAFE);
    f = good(); f.screen_free = false;
    CHECK(keep_safe(&f, false) == KEEP_WHY_SCREEN && keep_safe(&f, true) == KEEP_WHY_SCREEN);
    f = good(); f.folder_window = true;
    CHECK(keep_safe(&f, true) == KEEP_WHY_FOLDER);
    f.copy_window = true;                                       /* the more important reason */
    CHECK(keep_safe(&f, true) == KEEP_WHY_COPY);
    f = good(); f.io = MB;
    CHECK(keep_safe(&f, true) == KEEP_WHY_IO);
    f.io = MB - 1;
    CHECK(keep_safe(&f, true) == KEEP_SAFE);
}

TEST(only_automatic) {
    KeepFacts f = good();
    f.away = false;
    CHECK(keep_safe(&f, false) == KEEP_WHY_HERE && keep_safe(&f, true) == KEEP_SAFE);
    f = good(); f.age = 3599;
    CHECK(keep_safe(&f, false) == KEEP_WHY_SOON && keep_safe(&f, true) == KEEP_SAFE);
    f = good(); f.since_restart = 6 * 3600 - 1;
    CHECK(keep_safe(&f, false) == KEEP_WHY_SOON);
    f.since_restart++;
    CHECK(keep_safe(&f, false) == KEEP_SAFE);
}

TEST(reasons_have_words) {
    for (int w = KEEP_WHY_SCREEN; w <= KEEP_WHY_IO; w++) CHECK(keep_why_text((KeepWhy)w)[0]);
    CHECK(!keep_why_text(KEEP_SAFE)[0]);
}

TEST(limits_and_questions) {
    CHECK(keep_limit(0) == 150 && keep_limit(3) == 600 && keep_limit(4) == 0 && keep_limit(-1) == 0);
    CHECK(keep_limit_of(400) == 400 && keep_limit_of(0) == 250 && keep_limit_of(7) == 250);
    CHECK(keep_may_ask(100, 0) && !keep_may_ask(100000, 90000) && keep_may_ask(200000, 100000));
    CHECK(keep_may_ask(100, 5000));                             /* the clock went back */
    CHECK(keep_worth(100, 80) && !keep_worth(100, 81) && !keep_worth(100, 120));
    char q[200];
    keep_question(q, sizeof q, 300 * MB, 150 * MB);
    CHECK(!strcmp(q, "File Explorer uses 300 MB of memory. Restart it to free about 150 MB?"));
    keep_question(q, sizeof q, 300 * MB, 0);
    CHECK(!strstr(q, "about"));
}

TEST(log_lines) {
    KeepSample a = { .time = 2000000, .ram = 180 * MB, .bytes = 311 * MB, .threads = 218, .handles = 4000, .cpu_ms = 12345, .restart = true }, b;
    char line[200];
    keep_line(line, sizeof line, &a);
    CHECK(keep_read_line(line, &b) && b.time == a.time && b.ram == a.ram && b.bytes == a.bytes && b.threads == 218 && b.cpu_ms == 12345 && b.restart);
    CHECK(!keep_read_line(KEEP_LOG_HEAD, &b) && !keep_read_line("", &b) && !keep_read_line("1,2,3", &b) && !keep_read_line("1,2,3,4,5,6,0x\n", &b));
}

TEST(log_keeps_14_days) {
    KeepSample s = { .time = 5000000, .ram = 1 };
    char *one = keep_log_add(NULL, &s);
    CHECK(one && !strncmp(one, KEEP_LOG_HEAD, strlen(KEEP_LOG_HEAD)));
    char text[600];
    snprintf(text, sizeof text, "%snonsense\n5000001,2,2,2,2,2,0\n5000002,3,3", one);          /* the last line is cut */
    s.time = 5000000 + 14 * 86400 + 1;                                                      /* the first line is now too old */
    char *two = keep_log_add(text, &s);
    CHECK(two && !strstr(two, "nonsense") && !strstr(two, "5000000,") && strstr(two, "5000001,2") && !strstr(two, "5000002,"));
    int lines = 0;
    for (const char *p = two; p && (p = strchr(p, '\n')) != NULL; p++) lines++;
    CHECK(lines == 3);
    free(one);
    free(two);
}

TEST(settled_value) {
    CHECK(keep_settled(NULL) == 0 && keep_settled(KEEP_LOG_HEAD) == 0);
    CHECK(keep_settled("1000,500,1,1,1,1,0\n2000,500,1,1,1,1,1\n2100,90,1,1,1,1,0\n2700,120,1,1,1,1,0\n3300,140,1,1,1,1,0\n") == 120);
    CHECK(keep_settled("2000,500,1,1,1,1,1\n9000,300,1,1,1,1,0\n") == 0);                    /* the PC slept */
}

int main(void) {
    RUN(safe_time);
    RUN(only_automatic);
    RUN(reasons_have_words);
    RUN(limits_and_questions);
    RUN(log_lines);
    RUN(log_keeps_14_days);
    RUN(settled_value);
    return TEST_EXIT();
}
