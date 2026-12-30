/* test_soundid.c: a fingerprint of a made song with the real ffmpeg (src/play/soundid.c). No requests go out. Without an ffmpeg that has the
 * muxer chromaprint, the test does nothing. */
#include "test.h"

#include <stdlib.h>
#include <string.h>

#include "play/opts.h"
#include "play/soundid.h"
#include "plat/plat.h"

static wchar_t dir[900];
bool opts_state_file(const wchar_t *name, wchar_t *out) { return swprintf(out, PLAT_PATH_MAX, L"%ls" PLAT_SEPW L"%ls", dir, name) > 0; }

/* A WAV file: some notes with overtones, so the fingerprint has something to hold. */
static bool song(const wchar_t *path, int seconds, int step) {
    enum { RATE = 11025 };
    int n = RATE * seconds;
    int16_t *s = malloc(44 + (size_t)n * 2);
    if (!s) return false;
    uint32_t head[11] = { 0x46464952, 36 + (uint32_t)n * 2, 0x45564157, 0x20746D66, 16, 1 | 1 << 16, RATE, RATE * 2, 2 | 16 << 16, 0x61746164, (uint32_t)n * 2 };
    memcpy(s, head, 44);
    for (int i = 0; i < n; i++) {
        int note = 30 + (i / (RATE / 3) * step) % 23;      /* the time of one wave, in samples */
        s[22 + i] = (int16_t)((i % note) * 12000 / note - 6000 + (i % (note * 2)) * 6000 / (note * 2));
    }
    PlatFile *f = plat_file_open(path, PLAT_OPEN_WRITE | PLAT_CREATE_ALWAYS);
    bool ok = f && plat_file_write_all(f, s, 44 + (size_t)n * 2);
    if (f) plat_file_close(f);
    free(s);
    return ok;
}

static char a[60000], b[60000];

TEST(fingerprints) {
    if (!soundid_can(NULL, NULL)) { printf("  (skipped: no ffmpeg with chromaprint)\n"); return; }
    wchar_t x[950], y[950], z[950];
    swprintf(x, 950, L"%ls" PLAT_SEPW L"one \x05D0 song.wav", dir);
    swprintf(y, 950, L"%ls" PLAT_SEPW L"two.wav", dir);
    swprintf(z, 950, L"%ls" PLAT_SEPW L"none.wav", dir);
    CHECK(song(x, 40, 5) && song(y, 40, 7));
    CHECK(soundid_print(x, a, sizeof a, NULL, NULL) && soundid_print(x, b, sizeof b, NULL, NULL) && !strcmp(a, b));
    printf("  %d characters: %.40s\n", (int)strlen(a), a);
    CHECK(strspn(a, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_+/") == strlen(a));
    CHECK(!strncmp(a, "AQ", 2));                       /* algorithm 1, the one of the database */
    CHECK(soundid_print(y, b, sizeof b, NULL, NULL) && strcmp(a, b));
    char body[70000];
    CHECK(acoustid_body(40, a, body, sizeof body));
    CHECK(!soundid_print(z, b, sizeof b, NULL, NULL));
    plat_delete_file(x);
    plat_delete_file(y);
}

TEST(off_without_a_key) {
    AidFound f;
    CHECK(acoustid_app_key()[0] || (!soundid_on() && soundid_ask(L"x.mp3", 200, "", &f, NULL, NULL) == SOUND_NOTHING));
}

int main(void) {
    wchar_t temp[800];
    if (plat_temp_dir(temp, 800) <= 0) return 1;
    swprintf(dir, 900, L"%lsconqueror-sound-%u", temp, (unsigned)plat_process_id());
    plat_make_dirs(dir);
    SetEnvironmentVariableW(L"CONQUEROR_STATE_DIR", dir);
    RUN(fingerprints);
    RUN(off_without_a_key);
    plat_remove_dir(dir);
    return TEST_EXIT();
}
