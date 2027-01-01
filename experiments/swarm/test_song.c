/* test-text: as it is
 * The song reader of Swarm with a made-up song: quiet, loud, quiet, loud. */
#include "test.h"
#include "song.h"

#include <math.h>
#include <stdlib.h>

enum { RATE = 44100 };

static float noise(void) { return (float)rand() / (float)RAND_MAX * 2 - 1; }

TEST(parts_and_drops) {
    int n = RATE * 80;
    float *x = calloc((size_t)n, sizeof *x);
    srand(7);
    for (int i = 0; i < n; i++) {
        double t = (double)i / RATE;
        bool loud = (t >= 20 && t < 40) || t >= 60;
        x[i] = 0.10f * (float)sin(t * 6.2831853 * 660) + 0.05f * (float)sin(t * 6.2831853 * 990) + 0.002f * noise();
        if (loud) {
            double beat = fmod(t, 0.5);
            x[i] += 0.6f * (float)(sin(6.2831853 * 55 * beat) * exp(-beat * 7)) + 0.12f * noise() * (float)exp(-fmod(t, 0.25) * 20);
        }
    }
    static SongMap m;
    SongRules r = { 3, 1, 0.28f, 1, 1.9f, 0.3f, 0.3f, 0.8f, 1 };
    CHECK(song_map(x, n, RATE, &m));
    CHECK(!m.nblasts);
    song_blasts(&m, &r);
    printf("    %d parts, %d kinds, %d drops:", m.nparts, m.nkinds, m.ndrops);
    for (int i = 0; i < m.nparts; i++) printf(" %.1f=%d", m.part[i].start, m.part[i].kind);
    printf("\n");
    CHECK(m.ndrops == 2);
    CHECK(fabs(m.drop[0].at - 20) < 0.15 && fabs(m.drop[1].at - 60) < 0.15);
    CHECK(m.nparts == 4 && m.nkinds == 2);
    CHECK(m.part[0].kind == m.part[2].kind && m.part[1].kind == m.part[3].kind && m.part[0].kind != m.part[1].kind);
    CHECK(m.part[1].power > 0.9f && m.part[0].power < 0.1f);
    CHECK(song_part_at(&m, 0) == 0 && song_part_at(&m, 25) == 1 && song_part_at(&m, 79) == 3);
    CHECK(song_next_drop(&m, 21) == &m.drop[1] && !song_next_drop(&m, 70));
    /* Explosions: each drop and each beat (one in half a second), none in the quiet parts, the build-up or the first second of a drop. */
    printf("    %d explosions\n", m.nblasts);
    CHECK(m.nblasts >= 70 && m.nblasts <= 78);
    int drops = 0, late = 0;
    for (int i = 0; i < m.nblasts; i++) {
        double t = m.blast[i].at, beat = fmod(t + 0.02, 0.5);
        bool drop = t == m.drop[0].at || t == m.drop[1].at;
        drops += drop, late += !drop && beat > 0.08;
        CHECK((t > 19.8 && t < 40.2) || t > 59.8);
        CHECK(i == 0 || t - m.blast[i - 1].at > 0.27);
    }
    CHECK(drops == 2 && late == 0);
    CHECK(!song_last_blast(&m, 5) && song_last_blast(&m, m.blast[1].at + 0.1) == &m.blast[1]);
    /* The other rules. */
    r.gap = 2;
    song_blasts(&m, &r);
    CHECK(m.nblasts >= 14 && m.nblasts <= 20);
    for (int i = 1; i < m.nblasts; i++) CHECK(m.blast[i].at - m.blast[i - 1].at > 1.98);
    r.on = 1, r.drop_size = 0.5f;
    song_blasts(&m, &r);
    CHECK(m.nblasts == 2 && m.blast[0].at == m.drop[0].at && m.blast[0].punch <= 0.5f);
    r.on = 0;
    song_blasts(&m, &r);
    CHECK(!m.nblasts);
    r.on = 3, r.ease = 0;
    song_blasts(&m, &r);
    CHECK(m.nblasts == 2);
    SongRules mild = { 2, 1, 3.6f, 3.6f, 1.9f, 0.3f, 0.48f, 0.8f, 1 };
    song_blasts(&m, &mild);
    CHECK(m.nblasts >= 8 && m.nblasts <= 12);
    for (int i = 1; i < m.nblasts; i++) CHECK(m.blast[i].at - m.blast[i - 1].at > 3.5);
    song_map_free(&m);
    free(x);
}

TEST(short_and_silent) {
    static float x[RATE * 30];
    static SongMap m;
    SongRules r = { 3, 2, 0.1f, 0, 0, 0, 0, 1, 1 };
    CHECK(song_map(x, RATE / 10, RATE, &m) && m.nparts == 1 && !m.ndrops);
    for (r.on = 0; r.on < 4; r.on++) { song_blasts(&m, &r); CHECK(!m.nblasts); }
    song_map_free(&m);
    CHECK(song_map(x, RATE * 30, RATE, &m) && m.nparts == 1 && !m.ndrops);
    for (r.on = 0; r.on < 4; r.on++) { song_blasts(&m, &r); CHECK(!m.nblasts); }
    song_map_free(&m);
}

int main(void) {
    RUN(parts_and_drops);
    RUN(short_and_silent);
    return TEST_EXIT();
}
