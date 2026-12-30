/* bench_shuffle.c: bench_shuffle <player-log.txt>. The first 80% of the log are the past, the last 20% the test. For each song of the test, both
 * rules of the shuffle give the cost at the start of an order, from the past only. A good rule gives a low cost to the songs that the user
 * then wanted, and a high cost to the songs that the user then skipped. It only reads the log. The rules for the result are in
 * docs/plans/m31-player-covers-names-shuffle.md, C.6. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "play/opts.h"
#include "play/shuffle.h"
#include "play/store.h"
#include "play/taste.h"
#include "plat/plat.h"

static const char *file;
bool opts_state_file(const wchar_t *name, wchar_t *out) {
    return !wcscmp(name, L"player-log.txt") && plat_utf8_to_utf16(file, -1, out, PLAT_PATH_MAX) > 0;
}

typedef struct Case { double cost[2]; bool good; } Case;
static int which;
static int by_cost(const void *a, const void *b) {
    double x = ((const Case *)a)->cost[which], y = ((const Case *)b)->cost[which];
    return x < y ? -1 : x > y;
}

int main(int argc, char **argv) {
    if (argc != 2) { printf("bench_shuffle <player-log.txt>\n"); return 2; }
    file = argv[1];
    int n, m = 0, past, good = 0;
    const PlayEvent *v = plays_log_read(&n);
    past = n * 4 / 5;
    Case *c = calloc((size_t)n + 1, sizeof *c);
    if (!c) return 2;
    for (int i = past; i < n; i++) {
        bool liked = taste_liked(&v[i]) && !taste_early_skip(&v[i]);
        if (!liked && !taste_early_skip(&v[i])) continue;
        ShuffleSong s = { .hours = -1 };
        for (int k = 0; k < past; k++) {      /* what player-plays.txt had */
            if (v[k].song != v[i].song) continue;
            bool full = v[k].heard >= 30 || v[k].heard * 2 >= v[k].length;
            if (full) s.plays++;
            else if (v[k].end == 'n' || v[k].end == 'p' || v[k].end == 'x') s.skips++;
            s.hours = (double)(v[i].start - v[k].start) / 36000000000.0;
        }
        c[m].cost[0] = shuffle_start_cost(&s);
        Taste *t = taste_build(v, past, v[i].start);
        if (!t) { printf("Too few events: %d.\n", n); free(c); return 2; }
        TasteOf o = taste_of(t, v[i].song, v[i].hour);
        s.has_like = true, s.like = o.like, s.hour_fit = o.hour_fit;
        c[m].cost[1] = shuffle_start_cost(&s);
        taste_free(t);
        c[m++].good = liked;
        good += liked;
    }
    double auc[2], skips[2];
    for (which = 0; which < 2; which++) {
        double wins = 0;
        qsort(c, (size_t)m, sizeof *c, by_cost);
        for (int i = 0; i < m; i++)
            for (int k = 0; c[i].good && k < m; k++)
                if (!c[k].good) wins += c[i].cost[which] < c[k].cost[which] ? 1 : c[i].cost[which] > c[k].cost[which] ? 0 : 0.5;
        auc[which] = good && good < m ? wins / good / (m - good) : 0.5;
        int third = m / 3, bad = 0;
        for (int i = 0; i < third; i++) bad += !c[i].good;
        skips[which] = third ? (double)bad / third : 0;
        printf("%s rules: AUC %.3f, early skips in the cheapest third %.1f%%\n", which ? "New" : "Old", auc[which], skips[which] * 100);
    }
    bool enough = m >= 500, pass = enough && auc[1] >= auc[0] + 0.03 && skips[1] <= skips[0];
    printf("%d events, %d in the test (%d good). %s\n", n, m, good, !enough ? "Too few for a result: 500 are necessary." : pass ? "The new rules pass." : "The new rules do not pass.");
    free(c);
    return pass ? 0 : 1;
}
