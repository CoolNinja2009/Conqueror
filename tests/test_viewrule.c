/* The view that fits the items of a folder. */
#include "test.h"
#include "viewrule.h"

/* Files: "a.jpg b.srt". "/" at the end: a folder. "*" at the start: hidden. */
static ViewCount count(const char *list) {
    ViewCount c = { 0 };
    char buf[1024], *p = buf;
    snprintf(buf, sizeof buf, "%s", list);
    for (char *w = strtok(p, " "); w; w = strtok(NULL, " ")) {
        bool hidden = *w == '*', folder = w[strlen(w) - 1] == '/';
        if (hidden) w++;
        if (folder) w[strlen(w) - 1] = 0;
        const char *dot = strrchr(w, '.');
        viewrule_add(&c, w, dot && dot != w ? dot + 1 : "", 1000, folder, hidden);
    }
    return c;
}
static ViewFit fit(const char *list) { ViewCount c = count(list); return viewrule_fit(&c); }

TEST(kinds) {
    CHECK(fit("a.jpg b.JPG c.heic") == FIT_PICTURES);
    CHECK(fit("a.mp4 b.mkv c.jpg") == FIT_PICTURES);            /* pictures and videos count together */
    CHECK(fit("a.mp3 b.FLAC c.m4a") == FIT_SONGS);
    CHECK(fit("a.txt b.pdf c.docx") == FIT_NONE);
    CHECK(fit("") == FIT_NONE);
    CHECK(fit("jpg png gif") == FIT_NONE);                      /* names without an extension */
}

TEST(limits) {
    CHECK(fit("a.jpg b.jpg") == FIT_NONE);                      /* two are not enough */
    CHECK(fit("a.jpg b.jpg c.jpg x.txt y.txt") == FIT_PICTURES);    /* 60% */
    CHECK(fit("a.jpg b.jpg c.jpg x.txt y.txt z.txt") == FIT_NONE);  /* 50% */
    CHECK(fit("a.jpg b.jpg c.jpg a/ b/ c/") == FIT_NONE);       /* folders count */
    CHECK(fit("a.mp3 b.mp3 c.mp3 d.mp3 cover.jpg") == FIT_SONGS);
    CHECK(fit("a.mp3 b.mp3 c.mp3 a.jpg b.jpg c.jpg") == FIT_NONE);
}

TEST(files_that_go_with_others) {
    CHECK(fit("film.mkv film2.mkv film3.mkv film.en.srt film.de.srt film.nfo film2.srt film3.srt") == FIT_PICTURES);
    CHECK(fit("a.dng b.dng c.dng a.xmp b.xmp c.xmp") == FIT_PICTURES);
    CHECK(fit("1.flac 2.flac 3.flac album.cue album.log album.m3u8 folder.jpg") == FIT_SONGS);
    CHECK(fit("a.jpg b.jpg c.jpg Thumbs.db desktop.ini *x.txt *y.txt *z.txt .nomedia .git/") == FIT_PICTURES);
    CHECK(fit("*a.jpg *b.jpg *c.jpg") == FIT_NONE);
}

TEST(typescript_is_not_video) {
    ViewCount code = { 0 }, tv = { 0 };
    for (int i = 0; i < 5; i++) {
        viewrule_add(&code, "index.ts", "ts", 4000, false, false);
        viewrule_add(&tv, "news.ts", "TS", 900u << 20, false, false);
    }
    CHECK(viewrule_fit(&code) == FIT_NONE);
    CHECK(viewrule_fit(&tv) == FIT_PICTURES);
}

TEST(large_counts) {
    ViewCount c = { 30000000, 0, 20000000 };                    /* no overflow */
    CHECK(viewrule_fit(&c) == FIT_PICTURES);
}

TEST(when_to_decide) {
    CHECK(viewrule_ready(true, 0, 0));                          /* a small folder: in the first frame */
    CHECK(!viewrule_ready(false, 1000, 20));
    CHECK(viewrule_ready(false, 1000, 120));
    CHECK(!viewrule_ready(false, 5, 120));
    CHECK(viewrule_ready(false, 5, 400));
    CHECK(!viewrule_ready(false, 0, 5000));                     /* no items: nothing to show in a wrong view */
    CHECK(viewrule_wait(0, 0) == 120 && viewrule_wait(100, 100) == 20 && viewrule_wait(5, 120) == 280);
    CHECK(viewrule_wait(0, 5000) > 0);                          /* never a loop without a pause */
    for (uint32_t ms = 0, n = 0; !viewrule_ready(false, 5, ms); ms += viewrule_wait(5, ms)) CHECK(++n < 5);
}

int main(void) {
    RUN(kinds);
    RUN(limits);
    RUN(files_that_go_with_others);
    RUN(typescript_is_not_video);
    RUN(large_counts);
    RUN(when_to_decide);
    return TEST_EXIT();
}
