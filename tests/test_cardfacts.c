/* What the file cards show (cardfacts.c): ZIP and TAR names, damaged files, the wave of a sound and the worker. */
#include "test.h"
#include "cardfacts.h"
#include "plat/plat.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static wchar_t dir[600];
static const wchar_t *at(const wchar_t *leaf) { static wchar_t p[700]; swprintf(p, 700, L"%ls\\%ls", dir, leaf); return p; }
static void save(const wchar_t *leaf, const void *data, size_t n) { FILE *f = _wfopen(at(leaf), L"wb"); if (f) { fwrite(data, 1, n, f); fclose(f); } }
static void le(uint8_t *p, uint32_t v, int n) { for (int i = 0; i < n; i++) p[i] = (uint8_t)(v >> (8 * i)); }

static size_t zip(uint8_t *b, const char *const *names, int n) {
    size_t at_ = 30;                                     /* the reader looks only at the directory */
    memset(b, 0, 4096);
    size_t from = at_;
    for (int i = 0; i < n; i++) {
        le(b + at_, 0x02014B50, 4); le(b + at_ + 28, (uint32_t)strlen(names[i]), 2);
        memcpy(b + at_ + 46, names[i], strlen(names[i]));
        at_ += 46 + strlen(names[i]);
    }
    le(b + at_, 0x06054B50, 4); le(b + at_ + 10, (uint32_t)n, 2); le(b + at_ + 12, (uint32_t)(at_ - from), 4); le(b + at_ + 16, (uint32_t)from, 4);
    return at_ + 22;
}

static void tar_sum(uint8_t *h) {
    uint32_t sum = 0;
    memset(h + 148, ' ', 8);
    for (int k = 0; k < 512; k++) sum += h[k];
    snprintf((char *)h + 148, 8, "%06o", sum);
}

static size_t tar(uint8_t *b, const char *const *names, int n) {
    memset(b, 0, 16384);
    size_t p = 0;
    for (int i = 0; i < n; i++) {
        snprintf((char *)b + p, 100, "%s", names[i]);
        snprintf((char *)b + p + 124, 12, "%011o", 600);
        b[p + 156] = '0';
        tar_sum(b + p);
        p += 512 + 1024;
    }
    return p + 1024;
}

TEST(kinds) {
    CHECK(card_kind("ZIP") == CARD_ARCHIVE && card_kind("wav") == CARD_SOUND && card_kind("txt") == CARD_NOTHING && card_kind("") == CARD_NOTHING);
}

TEST(archives) {
    static uint8_t b[16384];
    static const char *const names[] = { "src/a.c", "src/b.c", "readme.md", "x/y/z", "d1/", "e", "f" };
    CardFacts f;
    save(L"a.zip", b, zip(b, names, 7));
    CHECK(card_read_archive(at(L"a.zip"), &f) && f.count == 7 && f.names == CARD_NAMES);
    CHECK(!strcmp(f.name[0], "src") && !strcmp(f.name[1], "readme.md") && !strcmp(f.name[2], "x") && !strcmp(f.name[3], "d1"));
    size_t n = zip(b, names, 7);
    for (size_t i = 0; i < n; i += 3) { zip(b, names, 7); b[i] ^= 0xFF; save(L"bad.zip", b, n); card_read_archive(at(L"bad.zip"), &f); }
    for (size_t i = 0; i < n; i += 7) { zip(b, names, 7); save(L"cut.zip", b, i); CHECK(!card_read_archive(at(L"cut.zip"), &f)); }
    save(L"a.tar", b, tar(b, names, 4));
    CHECK(card_read_archive(at(L"a.tar"), &f) && f.count == 4 && f.names == 3 && !strcmp(f.name[1], "readme.md"));
    static const char *const dotted[] = { "./", "./src/a.c", "./src/b.c", "./readme.md" };     /* "tar cf a.tar ." */
    save(L"a.tar", b, tar(b, dotted, 4));
    CHECK(card_read_archive(at(L"a.tar"), &f) && f.names == 2 && !strcmp(f.name[0], "src") && !strcmp(f.name[1], "readme.md"));
    n = tar(b, names, 4);                                /* the start of a long path is in the prefix, and a size can be binary */
    memcpy(b + 257, "ustar", 6); strcpy((char *)b + 345, "project/deep"); memset(b + 124, 0, 12); b[124] = 0x80; le(b + 134, 0x5802, 2); tar_sum(b);
    save(L"a.tar", b, n);
    CHECK(card_read_archive(at(L"a.tar"), &f) && f.count == 4 && f.bytes == 2400 && !strcmp(f.name[0], "project") && !strcmp(f.name[1], "src"));
    tar(b, names, 4); b[3] ^= 1; save(L"bad.tar", b, 8192);
    CHECK(!card_read_archive(at(L"bad.tar"), &f));
    save(L"none.zip", "hello", 5);
    CHECK(!card_read_archive(at(L"none.zip"), &f) && !card_read_archive(at(L"gone.zip"), &f));
}

static void wav(const wchar_t *leaf) {                    /* 2 s: the first half is silent */
    enum { N = 44100 * 2 };
    uint8_t *b = calloc(1, 44 + N * 2);
    if (!b) return;
    memcpy(b, "RIFF", 4); le(b + 4, 36 + N * 2, 4); memcpy(b + 8, "WAVEfmt ", 8); le(b + 16, 16, 4); le(b + 20, 1, 2); le(b + 22, 1, 2);
    le(b + 24, 44100, 4); le(b + 28, 88200, 4); le(b + 32, 2, 2); le(b + 34, 16, 2); memcpy(b + 36, "data", 4); le(b + 40, N * 2, 4);
    for (int i = N / 2; i < N; i++) le(b + 44 + i * 2, (uint32_t)(int)(12000 * sin(i * 0.06)), 2);
    save(leaf, b, 44 + N * 2);
    free(b);
}

TEST(sound) {
    wav(L"s.wav");
    PlatStat st;
    CHECK(plat_stat(at(L"s.wav"), &st));
    const CardFacts *f = NULL;       /* the worker has background priority: a busy PC makes it slow */
    for (int i = 0; i < 3000 && !f; i++) { f = cardfacts(at(L"s.wav"), st.written, st.size, CARD_SOUND); if (!f) plat_sleep(20); }
    CHECK(f && f->has);
    if (f && f->has) CHECK(f->bar[3] < 5 && f->bar[CARD_BARS - 6] > 80);
    save(L"bad.wav", "RIFFxxxx", 8);
    f = NULL;
    for (int i = 0; i < 3000 && !f; i++) { f = cardfacts(at(L"bad.wav"), 1, 8, CARD_SOUND); if (!f) plat_sleep(20); }
    CHECK(f && !f->has);
}

TEST(drive) {
    float r[DRIVE_POINTS], w[DRIVE_POINTS];
    wchar_t home[600], root[PLAT_PATH_MAX];
    plat_temp_dir(home, 600);
    CHECK(plat_drive_root(home, root, PLAT_PATH_MAX));
    bool ok = false;
    for (int i = 0; i < 40 && !ok; i++) { ok = drive_speed(root, r, w); plat_sleep(50); }
    printf("drive counters: %s\n", ok ? "yes" : "no");      /* a virtual PC can have none */
    for (int i = 0; i < DRIVE_POINTS; i++) CHECK(r[i] >= 0 && w[i] >= 0);
}

int main(void) {
    wchar_t home[500];
    plat_temp_dir(home, 500);
    swprintf(dir, 600, L"%ls\\conqueror-cardfacts-%u", home, plat_process_id());
    plat_make_dirs(dir);
    RUN(kinds); RUN(archives); RUN(sound); RUN(drive);
    cardfacts_stop();
    static const wchar_t *const made[] = { L"a.zip", L"bad.zip", L"cut.zip", L"a.tar", L"bad.tar", L"none.zip", L"s.wav", L"bad.wav" };
    for (int i = 0; i < 8; i++) plat_delete_file(at(made[i]));
    plat_remove_dir(dir);
    return TEST_EXIT();
}
