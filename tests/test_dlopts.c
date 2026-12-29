/* test_dlopts.c: the model of the download sheets (src/dlopts.c). */
#include "test.h"
#include "../src/dlopts.h"

#include <string.h>

static int64_t at(int y, int mo, int d, int h, int mi) {
    struct tm tm = { .tm_year = y - 1900, .tm_mon = mo - 1, .tm_mday = d, .tm_hour = h, .tm_min = mi, .tm_isdst = -1 };
    return (int64_t)mktime(&tm);
}

int main(void) {
    char out[2048];
    DlForm f = { .quality = "1080", .container = "mp4", .sound = "mp3", .subs = "en, de", .autosubs = true, .playlist = true };
    CHECK(dlopts_build(&f, out, sizeof out));
    CHECK(!strcmp(out, "quality=1080\ncontainer=mp4\nsubs=en,de\nautosubs=1\nitems=all\n"));
    f.audio = true;
    f.playlist = false;
    CHECK(dlopts_build(&f, out, sizeof out) && !strcmp(out, "sound=mp3\n"));
    DlForm g = { .hash = " SHA256:abcd ", .user = "me", .pass = " p=q", .name = " a b.zip ", .header = "X: 1\n2", .items = "1 3-5",
                 .playlist = true, .pick = true };
    CHECK(dlopts_build(&g, out, sizeof out));
    CHECK(!strcmp(out, "items=1,3-5\nname=a b.zip\nhash=abcd\nuser=me\npass= p=q\nheader=X: 1 2\npick=1\n"));
    CHECK(!dlopts_build(&g, out, 20) && !out[0]);
    DlForm none = { 0 };
    CHECK(dlopts_build(&none, out, sizeof out) && !out[0]);

    CHECK(dlopts_minutes("08:30") == 510 && dlopts_minutes("24:00") == -1 && dlopts_minutes("8") == -1 && dlopts_minutes("8:30x") == -1);
    CHECK(dlopts_slow_now(600, 540, 1020) && !dlopts_slow_now(1020, 540, 1020) && !dlopts_slow_now(100, 540, 1020));
    CHECK(dlopts_slow_now(1400, 1320, 360) && dlopts_slow_now(10, 1320, 360) && !dlopts_slow_now(700, 1320, 360));

    time_t now = (time_t)at(2026, 12, 30, 22, 0);
    CHECK(dlopts_start("", now) == 0);
    CHECK(dlopts_start("23:30", now) == at(2026, 12, 30, 23, 30) * 1000);
    CHECK(dlopts_start("06:00", now) == at(2026, 12, 31, 6, 0) * 1000);
    CHECK(dlopts_start("2027-01-02 07:15", now) == at(2027, 1, 2, 7, 15) * 1000);
    CHECK(dlopts_start("2026-02-31 07:15", now) == -1 && dlopts_start("2027-02-31 07:15", now) == -1);
    CHECK(dlopts_start("2026-12-30 21:00", now) == -1 && dlopts_start("soon", now) == -1);
    CHECK(dlopts_start("+90", now) == ((int64_t)now + 5400) * 1000 && dlopts_start("+0", now) == -1);

    RemoteDlEvent *r = calloc(3, sizeof *r);
    strcpy(r[0].name, "b"); strcpy(r[1].name, "A"); strcpy(r[2].name, "b");
    r[0].total = 5; r[1].total = 9; r[2].total = 1;
    r[1].state = REMOTE_DL_ACTIVE; r[1].down = 1;
    int o[3];
    dlopts_order(r, 3, DL_BY_NAME, false, o);
    CHECK(o[0] == 1 && o[1] == 0 && o[2] == 2);
    dlopts_order(r, 3, DL_BY_NAME, true, o);
    CHECK(o[0] == 0 && o[1] == 2 && o[2] == 1);
    dlopts_order(r, 3, DL_BY_SIZE, true, o);
    CHECK(o[0] == 1 && o[1] == 0 && o[2] == 2);
    dlopts_order(r, 3, DL_BY_LEFT, false, o);
    CHECK(o[0] == 1 && o[1] == 0);
    free(r);

    CHECK(dlopts_batch("http://a/img[001-100].jpg") == 100 && dlopts_batch("http://[::1]/a[2-3]") == 2 && dlopts_batch("http://a/[5-1]") == 1);
    CHECK(dlopts_batch("magnet:?xt=urn:btih:x&dn=a[01-12]") == 1 && dlopts_batch("C:\\a[01-12].torrent") == 1);
    CHECK(dlopts_batch("http://a/[1-2000]") == 1 && dlopts_batch("http://a/[x]") == 1);
    CHECK(dlopts_batch_link("http://a/img[001-100].jpg", 9, out, sizeof out) && !strcmp(out, "http://a/img010.jpg"));
    CHECK(dlopts_batch_link("http://a/b", 0, out, sizeof out) && !strcmp(out, "http://a/b") && !dlopts_batch_link("http://a/b", 0, out, 5));

    CHECK(dlopts_links("https://a/b magnet:?xt=urn:btih:1\r\n"));
    CHECK(!dlopts_links("see https://a/b") && !dlopts_links("") && !dlopts_links("https://") && !dlopts_links("file:///c"));
    return TEST_EXIT();
}
