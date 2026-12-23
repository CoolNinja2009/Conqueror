/* jpeghead.c: see jpeghead.h. The bytes come from any file, so each offset is checked before it is used.
 *
 * The order of Windows for the rating (measured with files that have more than one): the percent of EXIF (0x4749), the
 * stars of EXIF (0x4746), then XMP. For the date: DateTimeOriginal, then the others. The time offset of EXIF 2.31 does
 * not count. */
#include "jpeghead.h"

#include <string.h>

typedef struct Tiff { const uint8_t *b; size_t n; bool big; } Tiff;

static uint32_t g16(const Tiff *t, size_t o) {
    if (o > t->n || t->n - o < 2) return 0;
    return t->big ? (uint32_t)(t->b[o] << 8 | t->b[o + 1]) : (uint32_t)(t->b[o + 1] << 8 | t->b[o]);
}

static uint32_t g32(const Tiff *t, size_t o) {
    if (o > t->n || t->n - o < 4) return 0;
    return t->big ? g16(t, o) << 16 | g16(t, o + 2) : g16(t, o + 2) << 16 | g16(t, o);
}

/* The entry of a tag in a directory: its offset, or 0. */
static size_t entry(const Tiff *t, size_t ifd, uint32_t tag) {
    if (ifd < 8 || ifd > t->n || t->n - ifd < 2) return 0;
    size_t count = g16(t, ifd), at = ifd + 2;
    for (size_t i = 0; i < count && at <= t->n && t->n - at >= 12; i++, at += 12)
        if (g16(t, at) == tag) return at;
    return 0;
}

/* A number of type SHORT or LONG. False for another type. */
static bool number(const Tiff *t, size_t e, uint32_t *v) {
    uint32_t type = g16(t, e + 2);
    if (g32(t, e + 4) < 1 || (type != 3 && type != 4)) return false;
    *v = type == 3 ? g16(t, e + 8) : g32(t, e + 8);
    return true;
}

static int digits(const uint8_t *s, int n) {
    int v = 0;
    for (int i = 0; i < n; i++) {
        if (s[i] < '0' || s[i] > '9') return -1;
        v = v * 10 + s[i] - '0';
    }
    return v;
}

/* "2024:07:01 18:30:05". False when it is not a date. */
static bool date(const Tiff *t, size_t e, JpegHead *out) {
    uint32_t n = g32(t, e + 4), at = g32(t, e + 8);
    if (g16(t, e + 2) != 2 || n < 19 || at > t->n || t->n - at < 19) return false;
    const uint8_t *s = t->b + at;
    if (s[4] != ':' || s[7] != ':' || s[10] != ' ' || s[13] != ':' || s[16] != ':') return false;
    int y = digits(s, 4), mo = digits(s + 5, 2), d = digits(s + 8, 2);
    int h = digits(s + 11, 2), mi = digits(s + 14, 2), sec = digits(s + 17, 2);
    if (y < 1601 || mo < 1 || mo > 12 || d < 1 || d > 31 || h < 0 || h > 23 || mi < 0 || mi > 59 || sec < 0 || sec > 59) return false;
    out->year = y, out->month = mo, out->day = d;
    out->hour = h, out->minute = mi, out->second = sec;
    return true;
}

static bool holds(const uint8_t *b, size_t n, const char *word) {
    size_t k = strlen(word);
    for (size_t i = 0; i + k <= n; i++)
        if (b[i] == (uint8_t)word[0] && memcmp(b + i, word, k) == 0) return true;
    return false;
}

JpegAnswer jpeg_head(const uint8_t *b, size_t n, JpegHead *out) {
    static const char exif_id[6] = "Exif\0", xmp_id[] = "http://ns.adobe.com/x";
    memset(out, 0, sizeof *out);
    if (n < 4) return JPEG_MORE;
    if (b[0] != 0xFF || b[1] != 0xD8) return JPEG_ASK;
    bool rated = false, dated = false, exif = false;
    bool other_rating = false, other_date = false;   /* a value in a place that only the system reads */
    uint32_t turn = 1;
    size_t at = 2;
    for (;;) {
        if (n - at < 4) return JPEG_MORE;
        if (b[at] != 0xFF) return JPEG_ASK;
        uint8_t m = b[at + 1];
        if (m == 0xFF) { at++; continue; }                         /* a fill byte */
        if (m == 0xD9 || m == 0xDA || m == 0x01 || (m >= 0xD0 && m <= 0xD8)) return JPEG_ASK;   /* the picture before its size */
        size_t len = (size_t)b[at + 2] << 8 | b[at + 3];
        if (len < 2) return JPEG_ASK;
        if (n - at - 2 < len) return JPEG_MORE;
        const uint8_t *s = b + at + 4;
        size_t sn = len - 2;
        if (m == 0xE1 && sn >= 14 && memcmp(s, exif_id, sizeof exif_id) == 0) {
            if (exif) return JPEG_ASK;                             /* two of them */
            exif = true;
            Tiff t = { s + 6, sn - 6, s[6] == 'M' };
            if ((t.b[0] != 'I' && t.b[0] != 'M') || t.b[1] != t.b[0] || g16(&t, 2) != 42) return JPEG_ASK;
            size_t ifd = g32(&t, 4), e;
            uint32_t v;
            if ((e = entry(&t, ifd, 0x0112)) != 0 && !number(&t, e, &turn)) return JPEG_ASK;
            if ((e = entry(&t, ifd, 0x4749)) != 0) {
                if (!number(&t, e, &v) || v > 99) return JPEG_ASK;
                if (v) out->rating = (int)v, rated = true;
            }
            if (!rated && (e = entry(&t, ifd, 0x4746)) != 0) {
                static const int percent[6] = { 0, 1, 25, 50, 75, 99 };
                if (!number(&t, e, &v) || v > 5) return JPEG_ASK;
                if (v) out->rating = percent[v], rated = true;
            }
            if ((e = entry(&t, ifd, 0x8769)) != 0) {
                size_t sub = g32(&t, e + 8), d = entry(&t, sub, 0x9003);
                dated = d && date(&t, d, out);
                if (!dated && entry(&t, sub, 0x9004)) other_date = true;
            }
        } else if (m == 0xE1 && sn >= sizeof xmp_id - 1 && memcmp(s, xmp_id, sizeof xmp_id - 1) == 0) {
            if (holds(s, sn, "Rating")) other_rating = true;
            if (holds(s, sn, "Date")) other_date = true;
        } else if (m == 0xED) {                                    /* IPTC can have a date */
            other_date = true;
        } else if (m >= 0xC0 && m <= 0xCF && m != 0xC4 && m != 0xC8 && m != 0xCC) {
            if (sn < 6) return JPEG_ASK;
            int h = s[1] << 8 | s[2], w = s[3] << 8 | s[4];
            if (!w || !h) return JPEG_ASK;
            if ((!rated && other_rating) || (!dated && other_date)) return JPEG_ASK;
            bool side = turn >= 5 && turn <= 8;
            out->w = side ? h : w;
            out->h = side ? w : h;
            return JPEG_KNOWN;
        }
        at += 2 + len;
    }
}
