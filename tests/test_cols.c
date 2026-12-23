/* The columns of the Details layout: the saved order, widths and visibility, also from a version with fewer columns. */
#include "test.h"
#include "cols.h"

static bool order_is(int64_t saved, const char *want) {
    int seq[COLS_MOVABLE];
    char got[COLS_MOVABLE + 1] = "";
    cols_order_read(saved, seq);
    for (int i = 0; i < COLS_MOVABLE; i++) got[i] = (char)('0' + seq[i]);
    if (strcmp(got, want)) printf("    %lld gives %s, not %s\n", (long long)saved, got, want);
    return !strcmp(got, want);
}

TEST(order_of_older_versions) {
    CHECK(order_is(1234, "1234789"));               /* the default of a version with four columns that move */
    CHECK(order_is(4321, "4321789"));               /* its own order stays, and the new columns come after */
    CHECK(order_is(2143, "2143789"));
    CHECK(order_is(0, "1234789"));                  /* nothing saved */
}

TEST(order_that_is_not_correct) {
    CHECK(order_is(-5, "1234789"));
    CHECK(order_is(1231, "1234789"));               /* a column two times */
    CHECK(order_is(1235, "1234789"));               /* Tags can't move */
    CHECK(order_is(1230, "1234789"));
    CHECK(order_is(123478912345, "1234789"));
}

TEST(order_round_trip) {
    int seq[COLS_MOVABLE];
    cols_order_read(7891234, seq);
    CHECK(cols_order_write(seq) == 7891234);
    cols_order_read(1234, seq);
    CHECK(cols_order_write(seq) == 1234789);
}

TEST(order_move) {
    int seq[COLS_MOVABLE];
    cols_order_read(1234789, seq);
    CHECK(cols_order_move(seq, COL_RATING, 0) && cols_order_write(seq) == 7123489);
    CHECK(cols_order_move(seq, COL_RATING, 3) && cols_order_write(seq) == 1273489);   /* before the column at place 3 */
    CHECK(cols_order_move(seq, COL_RATING, COLS_MOVABLE) && cols_order_write(seq) == 1234897);
    CHECK(!cols_order_move(seq, COL_MODIFIED, 0));  /* it is there */
    CHECK(!cols_order_move(seq, COL_MODIFIED, 1));
    CHECK(!cols_order_move(seq, COL_NAME, 2));      /* Name is always first */
    CHECK(!cols_order_move(seq, COL_RATING, -1));
    CHECK(cols_order_write(seq) == 1234897);
    CHECK(cols_movable(COL_TAKEN) && cols_movable(COL_LENGTH) && !cols_movable(COL_NAME) && !cols_movable(COL_TAGS) &&
          !cols_movable(COL_GIT));
}

TEST(hidden) {
    uint32_t h = cols_hidden_read(0, 0);            /* a new user, or a state of an older version */
    CHECK(h == COLS_EXTRA);
    h = cols_hidden_read(1 << COL_TYPE, 0);
    CHECK(h == (COLS_EXTRA | (1u << COL_TYPE)));    /* what the user had hidden stays hidden */
    h &= ~(1u << COL_RATING);                       /* the user turns on Rating */
    CHECK(cols_hidden_write(h) == 1 << COL_TYPE);   /* an older version reads only its own columns */
    CHECK(cols_hidden_read(cols_hidden_write(h), cols_extra_write(h)) == h);
    CHECK(cols_hidden_read(0, (int64_t)COLS_EXTRA) == 0);
}

TEST(widths_of_older_versions) {
    float w[COL_COUNT];
    for (int i = 0; i < COL_COUNT; i++) w[i] = 100.0f + (float)i;
    CHECK(cols_widths_read("320,170,150,90,80,130,60", w, COL_COUNT) == 7);   /* saved before the new columns */
    CHECK(w[COL_NAME] == 320 && w[COL_MODIFIED] == 170 && w[COL_GIT] == 60);
    CHECK(w[COL_RATING] == 107 && w[COL_DIMS] == 108 && w[COL_TAKEN] == 109);   /* the default widths stay */
    CHECK(cols_widths_read("[300,160,140,90]", w, COL_COUNT) == 4);          /* the form in the saved tabs */
    CHECK(w[COL_NAME] == 300 && w[COL_SIZE] == 90 && w[COL_LENGTH] == 80);
    CHECK(cols_widths_read("", w, COL_COUNT) == 0 && w[COL_NAME] == 300);
    CHECK(cols_widths_read("1,2,3,4,5,6,7,8,9,10,11,12", w, COL_COUNT) >= COL_COUNT);   /* a newer version */
}

TEST(widths_round_trip) {
    float w[COL_COUNT], r[COL_COUNT] = { 0 };
    char s[256];
    for (int i = 0; i < COL_COUNT; i++) w[i] = 60.0f + 25.0f * (float)i;
    cols_widths_write(s, sizeof s, w, COL_COUNT);
    CHECK(cols_widths_read(s, r, COL_COUNT) == COL_COUNT);
    CHECK(memcmp(w, r, sizeof w) == 0);
}

int main(void) {
    RUN(order_of_older_versions);
    RUN(order_that_is_not_correct);
    RUN(order_round_trip);
    RUN(order_move);
    RUN(hidden);
    RUN(widths_of_older_versions);
    RUN(widths_round_trip);
    return TEST_EXIT();
}
