/* The line diff (src/ed/eddiff.c): empty sides, the same sides, an insert, a delete, a block move, repeated lines,
 * a seeded random test that checks that the ops cover both sides, and the time for 500,000 lines with 1,000
 * scattered edits (printed). */
#include "test.h"
#include "eddiff.h"

#include <stdbool.h>
#include <stdlib.h>
#include <time.h>

/* The ops cover a and b in order, with no gap; SAME ops have the same lines; ops next to each other differ in kind. */
static bool covers(const uint64_t *a, int an, const uint64_t *b, int bn, const EdDiffOp *ops, int n) {
    int x = 0, y = 0;
    for (int i = 0; i < n; i++) {
        const EdDiffOp *o = &ops[i];
        if (o->a != x || o->b != y || o->an < 0 || o->bn < 0 || (o->an == 0 && o->bn == 0)) return false;
        if (o->kind == ED_DIFF_SAME) {
            if (o->an != o->bn) return false;
            for (int k = 0; k < o->an; k++) if (a[o->a + k] != b[o->b + k]) return false;
        } else if (o->kind != ED_DIFF_CHANGE) {
            return false;
        }
        if (i && ops[i - 1].kind == o->kind) return false;
        x += o->an;
        y += o->bn;
    }
    return x == an && y == bn;
}

/* The number of lines that the ops keep as the same. */
static int same_lines(const EdDiffOp *ops, int n) {
    int s = 0;
    for (int i = 0; i < n; i++) if (ops[i].kind == ED_DIFF_SAME) s += ops[i].an;
    return s;
}

static int diff(const uint64_t *a, int an, const uint64_t *b, int bn, EdDiffOp **ops) {
    int n = eddiff_lines(a, an, b, bn, ops);
    CHECK(n >= 0);
    if (n >= 0) CHECK(covers(a, an, b, bn, *ops, n));
    return n;
}

TEST(empty_and_same) {
    EdDiffOp *ops = NULL;
    CHECK(eddiff_lines(NULL, 0, NULL, 0, &ops) == 0 && ops == NULL);
    uint64_t a[] = { 1, 2, 3 };
    int n = diff(a, 3, NULL, 0, &ops);
    CHECK(n == 1 && ops[0].kind == ED_DIFF_CHANGE && ops[0].an == 3 && ops[0].bn == 0);
    free(ops);
    n = diff(NULL, 0, a, 3, &ops);
    CHECK(n == 1 && ops[0].kind == ED_DIFF_CHANGE && ops[0].an == 0 && ops[0].bn == 3);
    free(ops);
    n = diff(a, 3, a, 3, &ops);
    CHECK(n == 1 && ops[0].kind == ED_DIFF_SAME && ops[0].an == 3);
    free(ops);
}

TEST(insert_delete_change) {
    uint64_t a[] = { 1, 2, 3, 4, 5 };
    uint64_t ins[] = { 1, 2, 9, 3, 4, 5 };
    EdDiffOp *ops = NULL;
    int n = diff(a, 5, ins, 6, &ops);
    CHECK(n == 3 && ops[1].kind == ED_DIFF_CHANGE && ops[1].a == 2 && ops[1].an == 0 && ops[1].b == 2 &&
          ops[1].bn == 1);
    free(ops);
    uint64_t del[] = { 1, 2, 4, 5 };
    n = diff(a, 5, del, 4, &ops);
    CHECK(n == 3 && ops[1].kind == ED_DIFF_CHANGE && ops[1].a == 2 && ops[1].an == 1 && ops[1].bn == 0);
    free(ops);
    uint64_t chg[] = { 1, 7, 3, 4, 5 };
    n = diff(a, 5, chg, 5, &ops);
    CHECK(n == 3 && ops[1].kind == ED_DIFF_CHANGE && ops[1].a == 1 && ops[1].an == 1 && ops[1].bn == 1);
    free(ops);
    /* Many changes at the two ends and in the middle. */
    uint64_t b2[] = { 0, 1, 2, 8, 4, 6 };
    n = diff(a, 5, b2, 6, &ops);
    CHECK(n > 0 && same_lines(ops, n) == 3);
    free(ops);
}

TEST(block_move) {
    /* Lines 10..19 move from the start to the end: the move is a delete and an insert, all else stays. */
    uint64_t a[40], b[40];
    for (int i = 0; i < 40; i++) a[i] = 100 + (uint64_t)i;
    for (int i = 0; i < 30; i++) b[i] = a[i < 10 ? i : i + 10];
    for (int i = 0; i < 10; i++) b[30 + i] = a[10 + i];
    EdDiffOp *ops = NULL;
    int n = diff(a, 40, b, 40, &ops);
    CHECK(n > 0 && same_lines(ops, n) == 30);
    free(ops);
}

TEST(repeated_lines) {
    /* Blank lines and braces repeat: no anchors, Myers does the work. */
    uint64_t a[] = { 7, 0, 7, 0, 8, 7, 0, 7 };
    uint64_t b[] = { 7, 0, 7, 7, 0, 8, 7, 0, 0, 7 };
    EdDiffOp *ops = NULL;
    int n = diff(a, 8, b, 10, &ops);
    CHECK(n > 0 && same_lines(ops, n) == 8);
    free(ops);
    /* All the same line, other counts. */
    uint64_t c[50], d[45];
    for (int i = 0; i < 50; i++) c[i] = 5;
    for (int i = 0; i < 45; i++) d[i] = 5;
    n = diff(c, 50, d, 45, &ops);
    CHECK(n == 2 && same_lines(ops, n) == 45);
    free(ops);
}

/* A small seeded random generator (xorshift). */
static uint64_t rng_state;
static uint64_t rnd(void) {
    rng_state ^= rng_state << 13;
    rng_state ^= rng_state >> 7;
    rng_state ^= rng_state << 17;
    return rng_state;
}

TEST(random_cover) {
    rng_state = 0x5EED2026ull;
    uint64_t *a = malloc(sizeof *a * 3000), *b = malloc(sizeof *b * 3000);
    int bad = 0;
    for (int run = 0; run < 400; run++) {
        int an = (int)(rnd() % 1200), alphabet = 2 + (int)(rnd() % 300);
        for (int i = 0; i < an; i++) a[i] = rnd() % (uint64_t)alphabet;
        /* b: a with random edits, or (one run in eight) a list without a relation. */
        int bn = 0;
        if (run % 8 == 7) {
            bn = (int)(rnd() % 1200);
            for (int i = 0; i < bn; i++) b[i] = rnd() % (uint64_t)alphabet;
        } else {
            for (int i = 0; i < an && bn < 2990; i++) {
                int r = (int)(rnd() % 100);
                if (r < 3) continue;                                         /* delete */
                if (r < 6) b[bn++] = rnd() % (uint64_t)alphabet;             /* insert */
                if (r < 9) { b[bn++] = rnd() % (uint64_t)alphabet; continue; }   /* change */
                b[bn++] = a[i];
            }
        }
        EdDiffOp *ops = NULL;
        int n = eddiff_lines(a, an, b, bn, &ops);
        if (n < 0 || !covers(a, an, b, bn, ops, n)) bad++;
        free(ops);
    }
    CHECK(bad == 0);
    if (bad) printf("  %d of 400 runs do not cover both sides\n", bad);
    /* A gap past the step limit: two long lists without a common line. */
    for (int i = 0; i < 3000; i++) { a[i] = 1000000 + (uint64_t)i; b[i] = 2000000 + (uint64_t)i; }
    EdDiffOp *ops = NULL;
    int n = diff(a, 3000, b, 2500, &ops);
    CHECK(n == 1 && ops[0].kind == ED_DIFF_CHANGE);
    free(ops);
    free(a);
    free(b);
}

TEST(timing_500k) {
    int an = 500000;
    uint64_t *a = malloc(sizeof *a * (size_t)an), *b = malloc(sizeof *b * (size_t)(an + 1000));
    rng_state = 0xC0FFEEull;
    for (int i = 0; i < an; i++) a[i] = rnd();
    /* 1,000 scattered edits: changes, inserts and deletes. */
    int bn = 0;
    for (int i = 0; i < an; i++) {
        if (i % 500 == 250) {
            int kind = (i / 500) % 3;
            if (kind == 0) { b[bn++] = rnd(); continue; }                  /* change */
            if (kind == 1) { b[bn++] = rnd(); b[bn++] = a[i]; continue; }  /* insert */
            continue;                                                      /* delete */
        }
        b[bn++] = a[i];
    }
#ifdef _WIN32
    LARGE_INTEGER f, t0, t1;
    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&t0);
#else
    struct timespec t0, t1;
    clock_gettime(CLOCK_MONOTONIC, &t0);
#endif
    EdDiffOp *ops = NULL;
    int n = eddiff_lines(a, an, b, bn, &ops);
#ifdef _WIN32
    QueryPerformanceCounter(&t1);
    double ms = (double)(t1.QuadPart - t0.QuadPart) * 1000.0 / (double)f.QuadPart;
#else
    clock_gettime(CLOCK_MONOTONIC, &t1);
    double ms = (t1.tv_sec - t0.tv_sec) * 1000.0 + (t1.tv_nsec - t0.tv_nsec) / 1e6;
#endif
    CHECK(n > 0 && covers(a, an, b, bn, ops, n));
    CHECK(same_lines(ops, n) == an - 1000 + 333);   /* each change and delete loses a line; inserts keep it */
    printf("  500,000 lines, 1,000 edits: %d ops in %.1f ms (target: below 100 ms)\n", n, ms);
    free(ops);
    free(a);
    free(b);
}

int main(void) {
    RUN(empty_and_same);
    RUN(insert_delete_change);
    RUN(block_move);
    RUN(repeated_lines);
    RUN(random_cover);
    RUN(timing_500k);
    return TEST_EXIT();
}
