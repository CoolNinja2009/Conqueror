/* The fast reader of JPEG headers (src/jpeghead.c): the rules for the rating and the date, the cases that it gives to the
 * system, broken and cut files, and the same answers as the system for real files. */
#include "test.h"
#include "jpeghead.h"

#include <stdlib.h>

typedef struct Out { uint8_t b[8192]; size_t n; } Out;

static void put(Out *o, const void *p, size_t n) { memcpy(o->b + o->n, p, n); o->n += n; }
static void put8(Out *o, int v) { o->b[o->n++] = (uint8_t)v; }
static void segment(Out *o, int marker, const void *p, size_t n) {
    put8(o, 0xFF); put8(o, marker);
    put8(o, (int)((n + 2) >> 8)); put8(o, (int)((n + 2) & 255));
    put(o, p, n);
}

static void n16(uint8_t *p, bool big, unsigned v) { p[big ? 0 : 1] = (uint8_t)(v >> 8); p[big ? 1 : 0] = (uint8_t)v; }
static void n32(uint8_t *p, bool big, unsigned v) { n16(p + (big ? 0 : 2), big, v >> 16); n16(p + (big ? 2 : 0), big, v & 0xFFFF); }
static void tag(uint8_t *p, bool big, unsigned id, unsigned type, unsigned count, unsigned v) {
    n16(p, big, id); n16(p + 2, big, type); n32(p + 4, big, count);
    if (type == 3) n16(p + 8, big, v); else n32(p + 8, big, v);
}

typedef struct Photo { bool big; int turn, stars, percent; const char *taken, *other, *xmp; bool iptc; int extra; } Photo;

/* A JPEG file up to its size: 640 x 480. */
static void make(Out *o, Photo p) {
    static const uint8_t jfif[14] = { 'J', 'F', 'I', 'F', 0, 1, 1, 0, 0, 1, 0, 1, 0, 0 };
    o->n = 0;
    put8(o, 0xFF); put8(o, 0xD8);
    segment(o, 0xE0, jfif, sizeof jfif);
    uint8_t e[256] = "Exif\0";
    uint8_t *t = e + 6;
    memcpy(t, p.big ? "MM" : "II", 2);
    n16(t + 2, p.big, 42);
    n32(t + 4, p.big, 8);
    int n = 0;
    uint8_t *d = t + 10;
    if (p.turn) tag(d + 12 * n++, p.big, 0x0112, 3, 1, (unsigned)p.turn);
    if (p.stars) tag(d + 12 * n++, p.big, 0x4746, 3, 1, (unsigned)p.stars);
    if (p.percent) tag(d + 12 * n++, p.big, 0x4749, 3, 1, (unsigned)p.percent);
    if (p.taken || p.other) tag(d + 12 * n++, p.big, 0x8769, 4, 1, 100);
    n16(t + 8, p.big, (unsigned)n);
    int m = 0;
    if (p.taken) { tag(t + 102 + 12 * m++, p.big, 0x9003, 2, 20, 140); memcpy(t + 140, p.taken, 19); }
    if (p.other) { tag(t + 102 + 12 * m++, p.big, 0x9004, 2, 20, 170); memcpy(t + 170, p.other, 19); }
    n16(t + 100, p.big, (unsigned)m);
    if (n) segment(o, 0xE1, e, 220);
    if (p.xmp) {
        uint8_t x[1024] = "http://ns.adobe.com/xap/1.0/";
        size_t k = strlen(p.xmp);
        memcpy(x + 29, p.xmp, k);
        segment(o, 0xE1, x, 29 + k);
    }
    if (p.iptc) segment(o, 0xED, "Photoshop 3.0", 14);
    if (p.extra) { uint8_t z[4096] = { 0 }; segment(o, 0xE2, z, (size_t)p.extra); }
    static const uint8_t size[15] = { 8, 480 >> 8, 480 & 255, 640 >> 8, 640 & 255, 3 };
    segment(o, 0xDB, size, 15);   /* a table: not the size */
    segment(o, 0xC4, size, 15);
    segment(o, 0xC2, size, 15);
}

static bool gives(Photo p, int rating, int w, int h, int year) {
    for (int big = 0; big < 2; big++) {
        Out o;
        JpegHead r;
        p.big = big != 0;
        make(&o, p);
        if (jpeg_head(o.b, o.n, &r) != JPEG_KNOWN || r.rating != rating || r.w != w || r.h != h || r.year != year) return false;
    }
    return true;
}
static bool asks(Photo p) {
    Out o;
    JpegHead r;
    make(&o, p);
    return jpeg_head(o.b, o.n, &r) == JPEG_ASK;
}

#define DATE "2024:03:02 10:11:12"

TEST(values) {
    CHECK(gives((Photo){ 0 }, 0, 640, 480, 0));
    CHECK(gives((Photo){ .turn = 1 }, 0, 640, 480, 0) && gives((Photo){ .turn = 3 }, 0, 640, 480, 0));
    CHECK(gives((Photo){ .turn = 6 }, 0, 480, 640, 0) && gives((Photo){ .turn = 8 }, 0, 480, 640, 0));
    CHECK(gives((Photo){ .stars = 1 }, 1, 640, 480, 0) && gives((Photo){ .stars = 5 }, 99, 640, 480, 0));
    CHECK(gives((Photo){ .stars = 3, .percent = 99 }, 99, 640, 480, 0));      /* the percent comes first, as in Windows */
    CHECK(gives((Photo){ .stars = 4, .taken = DATE, .turn = 6 }, 75, 480, 640, 2024));
    CHECK(gives((Photo){ .taken = DATE, .extra = 4000 }, 0, 640, 480, 2024));
    Out o;
    JpegHead r;
    make(&o, (Photo){ .taken = DATE });
    CHECK(jpeg_head(o.b, o.n, &r) == JPEG_KNOWN && r.month == 3 && r.day == 2 && r.hour == 10 && r.minute == 11 && r.second == 12);
    CHECK(gives((Photo){ .taken = "0000:00:00 00:00:00" }, 0, 640, 480, 0));  /* a camera with no clock */
    CHECK(gives((Photo){ .taken = "    :  :     :  :  " }, 0, 640, 480, 0));
}

TEST(the_system_decides) {
    CHECK(asks((Photo){ .xmp = "xmp:Rating=\"4\"" }));                        /* a rating only in XMP */
    CHECK(gives((Photo){ .stars = 3, .xmp = "xmp:Rating=\"5\"" }, 50, 640, 480, 0));   /* EXIF comes first */
    CHECK(gives((Photo){ .xmp = "tiff:Make=\"X\"" }, 0, 640, 480, 0));
    CHECK(asks((Photo){ .xmp = "xmp:CreateDate=\"2020-01-02\"" }));
    CHECK(gives((Photo){ .taken = DATE, .xmp = "xmp:CreateDate=\"2020-01-02\"" }, 0, 640, 480, 2024));
    CHECK(asks((Photo){ .other = DATE }));                                    /* only the date of the scan */
    CHECK(asks((Photo){ .iptc = true }) && gives((Photo){ .iptc = true, .taken = DATE }, 0, 640, 480, 2024));
    CHECK(asks((Photo){ .stars = 9 }) && asks((Photo){ .percent = 150 }));
    JpegHead r;
    CHECK(jpeg_head((const uint8_t *)"\x89PNG\r\n\x1A\n", 8, &r) == JPEG_ASK);
    CHECK(jpeg_head((const uint8_t *)"\xFF\xD8\xFF\xDA\0\2\0\0", 8, &r) == JPEG_ASK);   /* the picture with no size before it */
}

/* Each cut length, in a buffer of exactly that size, so that a read past the end stops the test under a checker. */
TEST(cut_and_broken_files) {
    Out o;
    make(&o, (Photo){ .turn = 6, .stars = 4, .taken = DATE, .xmp = "xmp:Rating=\"4\"" });
    int known = 0;
    for (size_t n = 0; n < o.n; n++) {
        uint8_t *b = malloc(n ? n : 1);
        JpegHead r;
        if (!b) return;
        memcpy(b, o.b, n);
        known += jpeg_head(b, n, &r) == JPEG_KNOWN;
        free(b);
    }
    CHECK(known == 0);                              /* the size is last: no cut file is complete */
    uint32_t seed = 12345;
    int bad = 0;
    for (int k = 0; k < 200000; k++) {
        uint8_t *b = malloc(o.n);
        JpegHead r;
        if (!b) return;
        memcpy(b, o.b, o.n);
        for (int j = 0; j < 1 + k % 6; j++) {
            seed = seed * 1664525u + 1013904223u;
            b[(seed >> 8) % o.n] = (uint8_t)(seed >> 24);
        }
        if (jpeg_head(b, o.n, &r) == JPEG_KNOWN)
            bad += r.rating < 0 || r.rating > 99 || r.w < 1 || r.w > 65535 || r.h < 1 || r.h > 65535 || r.month > 12 || r.day > 31;
        free(b);
    }
    CHECK(bad == 0);
}

int main(void) {
    RUN(values);
    RUN(the_system_decides);
    RUN(cut_and_broken_files);
    return TEST_EXIT();
}
