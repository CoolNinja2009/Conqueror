/* doc_pic.c: the picture mode of ConquerorDoc (doc_pic.h). doc_piclayers.c has the files with layers, doc_pic3d.c the 3D models,
 * doc_picraw.c the pictures of old cameras that are not JPEG files.
 *
 * Most formats keep a finished picture: a camera puts a JPEG into its RAW file, a design program puts a preview into its document. So
 * this file mainly finds that picture. All offsets and sizes come from files that are not trusted: each read goes through PicSrc, which
 * checks it, and each loop has a limit. */
#include "doc_pic.h"
#include "plat/plat_doc_pdf.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "miniz.h"

#define STB_IMAGE_STATIC
#define STB_IMAGE_IMPLEMENTATION
#define STBI_NO_STDIO
#define STBI_NO_PSD
#define STBI_MAX_DIMENSIONS 40000
#define STB_IMAGE_WRITE_STATIC
#define STB_IMAGE_WRITE_IMPLEMENTATION
#define STBI_WRITE_NO_STDIO
#define STBTT_STATIC
#define STB_TRUETYPE_IMPLEMENTATION
#if defined(_MSC_VER)
#  pragma warning(push, 0)
#  pragma warning(disable : 4100 4189 4244 4245 4456 4457 4505 4701 4702 4703 4706 4996)
#elif defined(__GNUC__)
#  pragma GCC diagnostic push
#  pragma GCC diagnostic ignored "-Wunused-function"
#  pragma GCC diagnostic ignored "-Wsign-compare"
#  pragma GCC diagnostic ignored "-Wimplicit-fallthrough"
#endif
#include "stb_image.h"
#include "stb_image_write.h"
#include "stb_truetype.h"
#if defined(_MSC_VER)
#  pragma warning(pop)
#  pragma warning(disable : 4505)
#elif defined(__GNUC__)
#  pragma GCC diagnostic pop
#endif

#define COUNT(a) ((int)(sizeof(a) / sizeof *(a)))

/* ---- the file ---------------------------------------------------------------------------------------------------- */

static bool window(PicSrc *s, uint64_t off) {
    if (off >= s->at && off < s->at + s->got) return true;
    if (off >= s->size) return false;
    s->at = off;
    if (!plat_file_read_at(s->f, off, s->win, sizeof s->win, &s->got)) s->got = 0;
    return s->got > 0;
}

int pic_u8(PicSrc *s, uint64_t off) { return window(s, off) ? s->win[off - s->at] : 0; }

uint32_t pic_u16(PicSrc *s, uint64_t off, bool big) {
    uint32_t a = (uint32_t)pic_u8(s, off), b = (uint32_t)pic_u8(s, off + 1);
    return big ? a << 8 | b : b << 8 | a;
}

uint32_t pic_u32(PicSrc *s, uint64_t off, bool big) {
    uint32_t a = pic_u16(s, off, big), b = pic_u16(s, off + 2, big);
    return big ? a << 16 | b : b << 16 | a;
}

bool pic_read(PicSrc *s, uint64_t off, void *dst, size_t n) {
    if (off > s->size || n > s->size - off) return false;
    uint8_t *d = dst;
    while (n) {
        if (n >= sizeof s->win) {
            uint32_t want = n > 1u << 30 ? 1u << 30 : (uint32_t)n, got = 0;
            if (!plat_file_read_at(s->f, off, d, want, &got) || !got) return false;
            d += got, off += got, n -= got;
            continue;
        }
        if (!window(s, off)) return false;
        size_t have = (size_t)(s->at + s->got - off);
        if (have > n) have = n;
        memcpy(d, s->win + (off - s->at), have);
        d += have, off += have, n -= have;
    }
    return true;
}

uint8_t *pic_load(PicSrc *s, uint64_t off, uint64_t n) {
    if (!n || n > PIC_LOAD || off > s->size || n > s->size - off) return NULL;
    uint8_t *b = malloc((size_t)n + 1);
    if (!b) return NULL;
    if (!pic_read(s, off, b, (size_t)n)) { free(b); return NULL; }
    b[n] = 0;
    return b;
}

/* ---- the new picture ---------------------------------------------------------------------------------------------- */

static void save(void *ctx, void *data, int n) {
    PicOut *o = ctx;
    if (o->ok && n > 0) o->ok = plat_file_write_all(o->f, data, (size_t)n);
}

/* Averages src into dw x dh, which are not larger. */
static uint8_t *shrink(const uint8_t *src, int w, int h, int dw, int dh) {
    uint8_t *out = malloc((size_t)dw * dh * 4);
    if (!out) return NULL;
    for (int y = 0; y < dh; y++) {
        int y0 = (int)((int64_t)y * h / dh), y1 = (int)((int64_t)(y + 1) * h / dh);
        if (y1 <= y0) y1 = y0 + 1;
        for (int x = 0; x < dw; x++) {
            int x0 = (int)((int64_t)x * w / dw), x1 = (int)((int64_t)(x + 1) * w / dw);
            if (x1 <= x0) x1 = x0 + 1;
            uint64_t r = 0, g = 0, b = 0, a = 0, n = 0;
            for (int yy = y0; yy < y1; yy++) {
                const uint8_t *p = src + ((size_t)yy * w + x0) * 4;
                for (int xx = x0; xx < x1; xx++, p += 4, n++) r += p[0] * p[3], g += p[1] * p[3], b += p[2] * p[3], a += p[3];
            }
            uint8_t *d = out + ((size_t)y * dw + x) * 4;
            d[0] = (uint8_t)(a ? r / a : 0), d[1] = (uint8_t)(a ? g / a : 0), d[2] = (uint8_t)(a ? b / a : 0), d[3] = (uint8_t)(a / n);
        }
    }
    return out;
}

bool pic_put_rgba(PicOut *o, const uint8_t *rgba, int w, int h) { return pic_put_turned(o, rgba, w, h, 0); }

/* An EXIF block that has the orientation only. */
static bool put_turn(PicOut *o, int turn) {
    const uint8_t app1[36] = { 0xFF, 0xE1, 0, 34, 'E', 'x', 'i', 'f', 0, 0, 'M', 'M', 0, 42, 0, 0, 0, 8, 0, 1,
                               0x01, 0x12, 0, 3, 0, 0, 0, 1, 0, (uint8_t)turn, 0, 0, 0, 0, 0, 0 };
    return plat_file_write_all(o->f, app1, sizeof app1);
}

typedef struct Bytes { uint8_t *b; size_t n, cap; bool bad; } Bytes;
static void keep(void *ctx, void *data, int n) {
    Bytes *m = ctx;
    if (m->bad || n <= 0) return;
    if (m->n + (size_t)n > m->cap) {
        size_t cap = (m->cap ? m->cap * 2 : 1 << 20) + (size_t)n;
        uint8_t *b = realloc(m->b, cap);
        if (!b) { m->bad = true; return; }
        m->b = b, m->cap = cap;
    }
    memcpy(m->b + m->n, data, (size_t)n);
    m->n += (size_t)n;
}

bool pic_put_turned(PicOut *o, const uint8_t *rgba, int w, int h, int turn) {
    if (!rgba || w < 1 || h < 1) return false;
    uint8_t *small = NULL;
    if (w > PIC_EDGE || h > PIC_EDGE) {
        int dw = w >= h ? PIC_EDGE : (int)((int64_t)w * PIC_EDGE / h), dh = w >= h ? (int)((int64_t)h * PIC_EDGE / w) : PIC_EDGE;
        if (dw < 1) dw = 1;
        if (dh < 1) dh = 1;
        small = shrink(rgba, w, h, dw, dh);
        if (!small) return false;
        rgba = small, w = dw, h = dh;
    }
    bool solid = true;
    size_t n = (size_t)w * h;
    for (size_t i = 0; i < n && solid; i++) solid = rgba[i * 4 + 3] == 255;
    o->ok = true;
    if (solid && (n > 256 * 256 || turn > 1)) {
        Bytes m = { 0 };
        o->ok = stbi_write_jpg_to_func(keep, &m, w, h, 4, rgba, 92) && !m.bad && m.n > 2 && plat_file_write_all(o->f, m.b, 2) &&
                (turn < 2 || put_turn(o, turn)) && plat_file_write_all(o->f, m.b + 2, m.n - 2);
        free(m.b);
    } else {
        stbi_write_png_compression_level = 5;
        if (!stbi_write_png_to_func(save, o, w, h, 4, rgba, w * 4)) o->ok = false;
    }
    free(small);
    return o->ok;
}

uint8_t *pic_decode(const uint8_t *data, size_t n, int *w, int *h) {
    int comp;
    if (n > INT32_MAX || !stbi_info_from_memory(data, (int)n, w, h, &comp) || (int64_t)*w * *h > 250000000) return NULL;
    stbi_convert_iphone_png_to_rgb(1);
    stbi_set_unpremultiply_on_load(1);
    return stbi_load_from_memory(data, (int)n, w, h, &comp, 4);
}

static bool is_jpeg(const uint8_t *d, size_t n) { return n > 4 && d[0] == 0xFF && d[1] == 0xD8 && d[2] == 0xFF; }
static bool is_png(const uint8_t *d, size_t n) { return n > 33 && !memcmp(d, "\x89PNG\r\n\x1a\n", 8); }

/* The orientation that a JPEG has itself. 0: none. */
static int jpeg_turn(const uint8_t *d, size_t n) {
    for (size_t i = 2; i + 4 < n && d[i] == 0xFF && d[i + 1] != 0xDA;) {
        size_t len = (size_t)d[i + 2] << 8 | d[i + 3];
        if (len < 2 || i + 2 + len > n) return 0;
        const uint8_t *t = d + i + 10;
        if (d[i + 1] == 0xE1 && len > 22 && !memcmp(d + i + 4, "Exif\0", 6)) {
            size_t m = len - 8;
            bool big = t[0] == 'M';
#define R16(at) (big ? (uint32_t)t[at] << 8 | t[(at) + 1] : (uint32_t)t[(at) + 1] << 8 | t[at])
#define R32(at) (big ? R16(at) << 16 | R16((at) + 2) : R16((at) + 2) << 16 | R16(at))
            size_t at = R32(4);
            if (at + 2 > m) return 0;
            uint32_t count = R16(at);
            for (uint32_t k = 0; k < count && at + 2 + (k + 1) * 12 <= m; k++) {
                size_t e = at + 2 + k * 12;
                if (R16(e) == 0x112) { uint32_t v = R16(e + 8); return v >= 1 && v <= 8 ? (int)v : 0; }
            }
#undef R16
#undef R32
            return 0;
        }
        i += 2 + len;
    }
    return 0;
}

bool pic_put_file(PicOut *o, const uint8_t *data, size_t n, int turn) {
    if (!data || n < 12) return false;
    bool jpeg = is_jpeg(data, n), png = is_png(data, n);
    int w = 0, h = 0, comp;
    if (jpeg) {
        int own = jpeg_turn(data, n);
        if (own) turn = own;
    } else turn = 0;
    bool known = n <= INT32_MAX && stbi_info_from_memory(data, (int)n, &w, &h, &comp);
    bool apple = png && !memcmp(data + 12, "CgBI", 4);
    if (known && (w > PIC_EDGE || h > PIC_EDGE || apple || (!jpeg && !png))) {
        uint8_t *px = pic_decode(data, n, &w, &h);
        bool ok = px && pic_put_turned(o, px, w, h, turn);
        free(px);
        if (ok || !(jpeg || png)) return ok;
    }
    bool web = n > 16 && !memcmp(data, "RIFF", 4) && !memcmp(data + 8, "WEBP", 4);
    if (!known && !web && !jpeg) return false;
    if (jpeg && turn > 1 && !jpeg_turn(data, n))
        return o->ok = plat_file_write_all(o->f, data, 2) && put_turn(o, turn) && plat_file_write_all(o->f, data + 2, n - 2);
    return o->ok = plat_file_write_all(o->f, data, n);
}

uint8_t *pic_base64(const char *t, size_t len, size_t *n) {
    uint8_t *out = malloc(len / 4 * 3 + 4);
    uint32_t v = 0;
    int bits = 0;
    *n = 0;
    for (size_t i = 0; out && i < len; i++) {
        int c = (unsigned char)t[i];
        if (c == '&') { while (i < len && t[i] != ';') i++; continue; }   /* a line break in XMP: "&#xA;" */
        int d = c >= 'A' && c <= 'Z' ? c - 'A' : c >= 'a' && c <= 'z' ? c - 'a' + 26 : c >= '0' && c <= '9' ? c - '0' + 52
              : c == '+' || c == '-' ? 62 : c == '/' || c == '_' ? 63 : -1;
        if (c == '=') break;
        if (d < 0) continue;
        v = v << 6 | (uint32_t)d;
        if ((bits += 6) >= 8) out[(*n)++] = (uint8_t)(v >> (bits -= 8));
    }
    return out;
}

/* ---- pictures inside any file ------------------------------------------------------------------------------------- */

typedef struct Found { uint64_t off, len; int w, h; } Found;
typedef struct Finds { Found at[48]; int n, turn; uint64_t seen[96]; int nseen; PicStrip kodak, rgb; } Finds;

/* A JPEG that a screen can show starts at off: its size, and with len also its end. The data of a RAW file is also a JPEG, but a lossless
 * one, which fails here. */
static bool jpeg_at(PicSrc *s, uint64_t off, Found *f, bool len) {
    if (pic_u8(s, off) != 0xFF || pic_u8(s, off + 1) != 0xD8 || pic_u8(s, off + 2) != 0xFF) return false;
    uint64_t p = off + 2;
    f->off = off;
    f->w = 0;
    for (int guard = 0; guard < 4000 && p + 2 <= s->size; guard++) {
        if (pic_u8(s, p) != 0xFF) return false;
        int m = pic_u8(s, p + 1);
        if (m == 0xFF) { p++; continue; }
        if (m == 0xD9) { f->len = p + 2 - off; return f->w > 0; }
        if (m < 0xC0 || (m >= 0xD0 && m <= 0xD8)) return false;
        uint32_t n = pic_u16(s, p + 2, true);
        if (n < 2) return false;
        if (m >= 0xC0 && m <= 0xCF && m != 0xC4 && m != 0xC8 && m != 0xCC) {
            int parts = pic_u8(s, p + 9);
            if (m > 0xC2 || pic_u8(s, p + 4) != 8 || (parts != 1 && parts != 3 && parts != 4)) return false;
            f->h = (int)pic_u16(s, p + 5, true), f->w = (int)pic_u16(s, p + 7, true);
            if (f->w < 16 || f->h < 16) return false;
            if (!len) return true;
        }
        p += 2 + n;
        if (m != 0xDA) continue;
        if (!f->w) return false;
        for (;; p++) {   /* the pixels, to the next real mark */
            if (!window(s, p)) return false;
            const uint8_t *b = s->win + (p - s->at), *hit = memchr(b, 0xFF, (size_t)(s->at + s->got - p));
            if (!hit) { p = s->at + s->got - 1; continue; }
            p += (uint64_t)(hit - b);
            int next = pic_u8(s, p + 1);
            if (next && next != 0xFF && (next < 0xD0 || next > 0xD7)) break;
        }
    }
    return false;
}

static bool png_at(PicSrc *s, uint64_t off, Found *f) {
    if (pic_u32(s, off, true) != 0x89504E47 || pic_u32(s, off + 4, true) != 0x0D0A1A0A) return false;
    f->off = off;
    f->w = (int)pic_u32(s, off + 16, true), f->h = (int)pic_u32(s, off + 20, true);
    if (f->w < 1 || f->h < 1 || f->w > 40000 || f->h > 40000) return false;
    uint64_t p = off + 8;
    for (int i = 0; i < 100000 && p + 12 <= s->size; i++) {
        uint32_t n = pic_u32(s, p, true), type = pic_u32(s, p + 4, true);
        p += 12 + (uint64_t)n;
        if (type == 0x49454E44) { f->len = p - off; return p <= s->size; }
    }
    return false;
}

static void offer(PicSrc *s, Finds *c, uint64_t off, uint64_t len) {
    Found f = { 0 };
    if (!len || off >= s->size || c->n == COUNT(c->at)) return;
    for (int i = 0; i < c->n; i++) if (c->at[i].off == off) return;
    if (!jpeg_at(s, off, &f, false)) return;
    f.len = len > s->size - off ? s->size - off : len;
    c->at[c->n++] = f;
}

static void scan(PicSrc *s, Finds *c, uint64_t from, bool png) {
    for (uint64_t p = from; p < s->size && c->n < COUNT(c->at);) {
        if (!window(s, p)) return;
        const uint8_t *b = s->win + (p - s->at), *end = s->win + s->got, *hit = b;
        while (hit < end && *hit != 0xFF && !(png && *hit == 0x89)) hit++;
        p += (uint64_t)(hit - b);
        if (hit == end) continue;
        Found f = { 0 };
        if (*hit == 0xFF ? jpeg_at(s, p, &f, true) : png_at(s, p, &f)) { c->at[c->n++] = f; p += f.len; }
        else p++;
    }
}

static int longest(const Found *f) { return f->w > f->h ? f->w : f->h; }

/* The smallest picture that is still sharp, else the largest one. */
static const Found *choose(const Finds *c, int enough) {
    const Found *best = NULL;
    for (int i = 0; i < c->n; i++) {
        const Found *f = &c->at[i];
        if (!best) best = f;
        else if (longest(best) < enough ? longest(f) > longest(best) : longest(f) >= enough && longest(f) < longest(best)) best = f;
    }
    return best;
}

static bool put_found(PicSrc *s, const Found *f, int turn, PicOut *o) {
    uint8_t *b = f ? pic_load(s, f->off, f->len) : NULL;
    bool ok = pic_put_file(o, b, b ? (size_t)f->len : 0, turn);
    free(b);
    return ok;
}

/* The largest picture that can be decoded. Used for files whose format is not public. */
static bool put_largest(PicSrc *s, PicOut *o) {
    Finds *c = calloc(1, sizeof *c);
    bool ok = false;
    if (c) scan(s, c, 0, true);
    for (int tries = 0; c && !ok && tries < 6 && c->n; tries++) {
        int best = 0;
        for (int i = 1; i < c->n; i++) if ((int64_t)c->at[i].w * c->at[i].h > (int64_t)c->at[best].w * c->at[best].h) best = i;
        uint8_t *b = pic_load(s, c->at[best].off, c->at[best].len);
        int w, h;
        uint8_t *px = b ? pic_decode(b, (size_t)c->at[best].len, &w, &h) : NULL;
        ok = px && w >= 32 && h >= 32 && pic_put_rgba(o, px, w, h);
        free(px);
        free(b);
        c->at[best] = c->at[--c->n];
    }
    free(c);
    return ok;
}

/* ---- camera RAW ---------------------------------------------------------------------------------------------------- */

/* A list of TIFF tags at base + off. Most RAW formats are TIFF files. */
static void tags(PicSrc *s, Finds *c, uint64_t base, uint64_t off, bool big, int depth) {
    for (int chain = 0; off && chain < 16; chain++) {
        uint64_t at = base + off;
        for (int i = 0; i < c->nseen; i++) if (c->seen[i] == at) return;
        if (c->nseen == COUNT(c->seen) || at + 2 > s->size || depth > 4) return;
        c->seen[c->nseen++] = at;
        uint32_t n = pic_u16(s, at, big), strip = 0, strip_len = 0, packed = 0, jpg = 0, jpg_len = 0, w = 0, h = 0, colour = 0;
        if (!n || n > 2000) return;
        for (uint32_t i = 0; i < n; i++) {
            uint64_t e = at + 2 + i * 12ull;
            uint32_t tag = pic_u16(s, e, big), type = pic_u16(s, e + 2, big), count = pic_u32(s, e + 4, big);
            uint32_t v = type == 3 ? pic_u16(s, e + 8, big) : pic_u32(s, e + 8, big);
            switch (tag) {
            case 0x0112: if (!c->turn && depth == 0 && v >= 1 && v <= 8) c->turn = (int)v; break;
            case 0x0100: w = v; break;
            case 0x0101: h = v; break;
            case 0x0103: packed = v; break;
            case 0x0106: colour = v; break;
            case 0x0111: if (count == 1) strip = v; break;
            case 0x0117: if (count == 1) strip_len = v; break;
            case 0x0201: jpg = v; break;
            case 0x0202: jpg_len = v; break;
            case 0x002E: if (type == 7) offer(s, c, base + v, count); break;   /* Panasonic: JpgFromRaw */
            case 0x014A:                                                      /* more lists */
                for (uint32_t k = 0; k < count && k < 16; k++)
                    tags(s, c, base, count == 1 ? v : pic_u32(s, base + v + k * 4ull, big), big, depth + 1);
                break;
            default: break;
            }
        }
        if (jpg && jpg_len) offer(s, c, base + jpg, jpg_len);
        if (strip && strip_len && (packed == 6 || packed == 7)) offer(s, c, base + strip, strip_len);
        if (strip && w <= 8192 && h <= 8192) {
            PicStrip p = { base + strip, (int)w, (int)h };
            if (packed == 65000 && colour == 6 && p.w > c->kodak.w) c->kodak = p;
            if (packed == 1 && colour == 2 && strip_len == w * h * 3 && p.w > c->rgb.w) c->rgb = p;
        }
        off = pic_u32(s, at + 2 + n * 12ull, big);
    }
}

static bool raw_photo(PicSrc *s, PicOut *o) {
    Finds *c = calloc(1, sizeof *c);
    if (!c) return false;
    uint8_t head[16] = { 0 };
    pic_read(s, 0, head, sizeof head);
    bool big = head[0] == 'M';
    if (!memcmp(head, "FUJIFILMCCD-RAW", 15)) {
        offer(s, c, pic_u32(s, 84, true), pic_u32(s, 88, true));
    } else if (!memcmp(head + 6, "HEAPCCDR", 8)) {
        c->turn = pic_crw_turn(s);
    } else if (!memcmp(head, "II", 2) || !memcmp(head, "MM", 2)) {
        tags(s, c, 0, pic_u32(s, 4, big), big, 0);
    } else if (!memcmp(head + 4, "ftypcrx ", 8)) {   /* Canon CR3: the box CMT1 is a small TIFF file with the orientation */
        for (uint64_t p = 0; p < 65536 && p + 16 < s->size; p++)
            if (pic_u8(s, p) == 'C' && pic_u32(s, p, true) == 0x434D5431) {
                bool order = pic_u8(s, p + 4) == 'M';
                tags(s, c, p + 4, pic_u32(s, p + 8, order), order, 0);
                break;
            }
    } else if (!memcmp(head, "\0MRM", 4)) {          /* Minolta: a block TTW has the tags */
        for (uint64_t p = 8, i = 0; i < 16 && p + 8 < s->size; i++, p += 8 + (uint64_t)pic_u32(s, p + 4, true))
            if (pic_u32(s, p, true) == 0x00545457) { tags(s, c, p + 8, pic_u32(s, p + 12, true), true, 0); break; }
    }
    const Found *f = choose(c, 1600);
    if (!f || longest(f) < 1000) scan(s, c, 0, false);
    bool ok = false;
    while (!ok && (f = choose(c, 1600)) != NULL) {
        ok = longest(f) >= 100 && put_found(s, f, c->turn, o);
        c->at[f - c->at] = c->at[c->n - 1];
        c->n--;
    }
    if (!ok) ok = pic_x3f(s, o) || (c->kodak.w && pic_kodak(s, &c->kodak, big, c->turn, o)) || (c->rgb.w && pic_rgb(s, &c->rgb, c->turn, o));
    free(c);
    return ok;
}

/* ---- ZIP containers ------------------------------------------------------------------------------------------------- */

static size_t zip_read(void *ctx, mz_uint64 off, void *dst, size_t n) { return pic_read(ctx, off, dst, n) ? n : 0; }

static char *zip_load(mz_zip_archive *z, int index, size_t *n) {
    mz_zip_archive_file_stat st;
    if (index < 0 || !mz_zip_reader_file_stat(z, (mz_uint)index, &st) || st.m_is_encrypted || !st.m_uncomp_size ||
        st.m_uncomp_size > PIC_LOAD / 2) return NULL;
    *n = (size_t)st.m_uncomp_size;
    char *b = malloc(*n + 1);
    if (!b || !mz_zip_reader_extract_to_mem(z, (mz_uint)index, b, *n, 0)) { free(b); return NULL; }
    b[*n] = 0;
    return b;
}

static bool zip_put(mz_zip_archive *z, int index, PicOut *o) {
    size_t n = 0;
    char *b = zip_load(z, index, &n);
    bool ok = pic_put_file(o, (uint8_t *)b, n, 0);
    free(b);
    return ok;
}

static char low(char c) { return c >= 'A' && c <= 'Z' ? (char)(c + 32) : c; }

static bool has(const char *text, const char *word) {
    for (; *text; text++) {
        int i = 0;
        while (word[i] && low(text[i]) == word[i]) i++;
        if (!word[i]) return true;
    }
    return false;
}

static bool ends(const char *text, const char *end) {
    size_t a = strlen(text), b = strlen(end);
    if (a < b) return false;
    for (size_t i = 0; i < b; i++) if (low(text[a - b + i]) != end[i]) return false;
    return true;
}

static bool picture_name(const char *n) {
    return ends(n, ".jpg") || ends(n, ".jpeg") || ends(n, ".png") || ends(n, ".webp") || ends(n, ".gif") || ends(n, ".bmp") || ends(n, ".jfif");
}

/* Numbers compare by value, so page 2 comes before page 10. */
static int by_name(const char *a, const char *b) {
    while (*a && *b) {
        if (*a >= '0' && *a <= '9' && *b >= '0' && *b <= '9') {
            while (*a == '0') a++;
            while (*b == '0') b++;
            int na = 0, nb = 0;
            while (a[na] >= '0' && a[na] <= '9') na++;
            while (b[nb] >= '0' && b[nb] <= '9') nb++;
            int d = na != nb ? na - nb : memcmp(a, b, (size_t)na);
            if (d) return d;
            a += na, b += nb;
            continue;
        }
        if (low(*a) != low(*b)) return (unsigned char)low(*a) - (unsigned char)low(*b);
        a++, b++;
    }
    return (unsigned char)*a - (unsigned char)*b;
}

/* The largest entry that is a picture and has one of the words in its name (no words: any picture). -1: none. */
static int zip_largest(mz_zip_archive *z, const char *const *words, const char *not) {
    int best = -1;
    uint64_t size = 0;
    mz_uint n = mz_zip_reader_get_num_files(z);
    for (mz_uint i = 0; i < n && i < 200000; i++) {
        mz_zip_archive_file_stat st;
        if (!mz_zip_reader_file_stat(z, i, &st) || st.m_is_directory || !picture_name(st.m_filename) || st.m_uncomp_size <= size ||
            has(st.m_filename, "__macosx") || (not && has(st.m_filename, not))) continue;
        bool good = !words;
        for (int k = 0; words && words[k]; k++) good = good || has(st.m_filename, words[k]);
        if (good) best = (int)i, size = st.m_uncomp_size;
    }
    return best;
}

/* The value of an attribute in one XML tag. */
static bool attr(const char *tag, const char *end, const char *name, char *out, size_t cap) {
    size_t n = strlen(name);
    for (const char *p = tag; p + n + 2 < end; p++) {
        if ((p[-1] != ' ' && p[-1] != '\n' && p[-1] != '\t' && p[-1] != '\r') || strncmp(p, name, n)) continue;
        const char *q = p + n;
        while (q < end && *q == ' ') q++;
        if (*q++ != '=') continue;
        while (q < end && *q == ' ') q++;
        char mark = *q++;
        if (mark != '"' && mark != '\'') return false;
        size_t k = 0;
        while (q < end && *q != mark && k + 1 < cap) out[k++] = *q++;
        out[k] = 0;
        return k > 0;
    }
    return false;
}

static void unescape(char *s) {
    char *d = s;
    for (; *s; s++) {
        unsigned v;
        if (*s == '%' && s[1] && s[2] && sscanf(s + 1, "%2x", &v) == 1) { *d++ = (char)v; s += 2; }
        else *d++ = *s;
    }
    *d = 0;
}

static bool epub(mz_zip_archive *z, PicOut *o) {
    char opf[512] = "", id[256] = "", href[512] = "", full[1100];
    size_t n = 0;
    char *box = zip_load(z, mz_zip_reader_locate_file(z, "META-INF/container.xml", NULL, 0), &n);
    const char *root = box ? strstr(box, "<rootfile ") : NULL;
    if (root) attr(root + 1, box + n, "full-path", opf, sizeof opf);
    free(box);
    char *xml = opf[0] ? zip_load(z, mz_zip_reader_locate_file(z, opf, NULL, 0), &n) : NULL;
    if (xml) {
        for (const char *p = xml; (p = strstr(p, "<meta")) != NULL; p++) {
            char name[64];
            const char *end = strchr(p, '>');
            if (!end) break;
            if (attr(p + 1, end, "name", name, sizeof name) && !strcmp(name, "cover") && attr(p + 1, end, "content", id, sizeof id)) break;
        }
        for (const char *p = xml; (p = strstr(p, "item")) != NULL; p++) {
            char v[256], h[512];
            const char *end = strchr(p, '>');
            if (!end) break;
            if (p == xml || (p[-1] != '<' && p[-1] != ':') || !attr(p + 1, end, "href", h, sizeof h)) continue;
            bool sure = attr(p + 1, end, "properties", v, sizeof v) && strstr(v, "cover-image");
            if (sure || (id[0] && attr(p + 1, end, "id", v, sizeof v) && !strcmp(v, id))) snprintf(href, sizeof href, "%s", h);
            if (sure) break;
        }
        free(xml);
        unescape(href);
        char *dir = strrchr(opf, '/');
        if (dir) dir[1] = 0;
        else opf[0] = 0;
        snprintf(full, sizeof full, "%s%s", opf, href);
        if (href[0] && picture_name(full) && zip_put(z, mz_zip_reader_locate_file(z, full, NULL, 0), o)) return true;
    }
    static const char *const cover[] = { "cover", NULL };
    return zip_put(z, zip_largest(z, cover, NULL), o) || zip_put(z, zip_largest(z, NULL, NULL), o);
}

static bool fiction_book(char *xml, size_t n, PicOut *o);

static bool from_zip(PicSrc *s, const char *ext, PicOut *o) {
    static const char *const names[] = {
        "mergedimage.png", "preview.png", "previews/preview.png", "Previews/preview.png", "thumbnail.png", "QuickLook/Thumbnail.png", "QuickLook/Preview.png",
        "preview.jpg", "QuickLook/Preview.jpg", "QuickLook/Thumbnail.jpg", "previews/thumbnail.png", "Metadata/plate_1.png", "Metadata/thumbnail.png",
        "docProps/thumbnail.jpeg", "docProps/thumbnail.jpg", "docProps/thumbnail.png", "Thumbnails/thumbnail.png", "thumbnails/Thumbnail.png",
        "iTunesArtwork" };
    static const char *const words[] = { "preview", "thumb", "cover", NULL };
    mz_zip_archive z = { 0 };
    z.m_pRead = zip_read;
    z.m_pIO_opaque = s;
    if (!mz_zip_reader_init(&z, s->size, 0)) return false;
    bool ok = false;
    mz_uint count = mz_zip_reader_get_num_files(&z);
    if (!strcmp(ext, "epub")) ok = epub(&z, o);
    else if (!strcmp(ext, "cbz")) {
        char first[512] = "", name[512];
        int at = -1;
        for (mz_uint i = 0; i < count && i < 100000; i++) {
            mz_zip_reader_get_filename(&z, i, name, sizeof name);
            if (picture_name(name) && !has(name, "__macosx") && (at < 0 || by_name(name, first) < 0)) at = (int)i, memcpy(first, name, sizeof first);
        }
        ok = zip_put(&z, at, o);
    } else if (!strcmp(ext, "fbz")) {
        size_t n = 0;
        char *xml = zip_load(&z, 0, &n);
        ok = xml && fiction_book(xml, n, o);
        free(xml);
    } else if (!strcmp(ext, "apk") || !strcmp(ext, "ipa")) {
        static const char *const launcher[] = { "ic_launcher.", "ic_launcher_round.", NULL }, *const icon[] = { "appicon", "ic_launcher", "app_icon", "icon.", NULL };
        ok = zip_put(&z, mz_zip_reader_locate_file(&z, "iTunesArtwork", NULL, 0), o) || zip_put(&z, zip_largest(&z, launcher, NULL), o) ||
             zip_put(&z, zip_largest(&z, icon, "background"), o);
    } else {
        for (int i = 0; i < COUNT(names) && !ok; i++) {
            int at = mz_zip_reader_locate_file(&z, names[i], NULL, 0);
            if (at >= 0) ok = zip_put(&z, at, o);
        }
        if (!ok) ok = zip_put(&z, zip_largest(&z, words, NULL), o);
        for (mz_uint i = 0; i < count && !ok && i < 1000 && !strcmp(ext, "3mf"); i++) {   /* the model itself */
            char name[512];
            size_t n = 0;
            mz_zip_reader_get_filename(&z, i, name, sizeof name);
            char *xml = ends(name, ".model") ? zip_load(&z, (int)i, &n) : NULL;
            ok = xml && pic_model_3mf(xml, n, o);
            free(xml);
        }
    }
    mz_zip_reader_end(&z);
    return ok;
}

/* The first picture of a TAR (a comic). */
static bool comic_tar(PicSrc *s, PicOut *o) {
    char first[101] = "", name[101];
    uint64_t at = 0, size = 0;
    for (uint64_t p = 0, i = 0; i < 100000 && p + 512 <= s->size; i++) {
        char number[13] = { 0 };
        if (!pic_read(s, p, name, 100) || !pic_read(s, p + 124, number, 12) || !name[0]) break;
        name[100] = 0;
        uint64_t n = strtoull(number, NULL, 8);
        if (n > s->size) break;
        if (picture_name(name) && (!first[0] || by_name(name, first) < 0)) memcpy(first, name, sizeof first), at = p + 512, size = n;
        p += 512 + (n + 511) / 512 * 512;
    }
    Found f = { at, size, 0, 0 };
    return size && put_found(s, &f, 0, o);
}

/* ---- books ---------------------------------------------------------------------------------------------------------- */

static bool fiction_book(char *xml, size_t n, PicOut *o) {
    char id[256] = "";
    const char *cover = strstr(xml, "<coverpage"), *end = cover ? strstr(cover, "</coverpage") : NULL;
    const char *ref = cover ? strstr(cover, "href=\"#") : NULL;
    if (ref && end && ref < end) {
        ref += 7;
        size_t k = strcspn(ref, "\"");
        if (k < sizeof id) memcpy(id, ref, k);
    }
    bool ok = false;
    for (const char *p = xml; !ok && (p = strstr(p, "<binary")) != NULL; p++) {
        char v[256];
        const char *body = strchr(p, '>');
        if (!body) break;
        if (id[0] && (!attr(p + 1, body, "id", v, sizeof v) || strcmp(v, id))) continue;
        const char *stop = strchr(++body, '<');
        size_t bytes;
        uint8_t *b = pic_base64(body, stop ? (size_t)(stop - body) : (size_t)(xml + n - body), &bytes);
        ok = pic_put_file(o, b, bytes, 0);
        free(b);
    }
    return ok;
}

/* Mobipocket and Kindle: a list of records. The header tells which record is the first picture and which one is the cover. */
static bool mobi(PicSrc *s, PicOut *o) {
    uint32_t n = pic_u16(s, 76, true);
    uint64_t head = pic_u32(s, 78, true);
    if (pic_u32(s, 60, true) != 0x424F4F4B || n < 2) return false;   /* BOOK */
    uint32_t first = pic_u32(s, head + 108, true), cover = UINT32_MAX;
    uint64_t exth = head + 16 + pic_u32(s, head + 20, true);
    if ((pic_u32(s, head + 128, true) & 0x40) && pic_u32(s, exth, true) == 0x45585448) {
        uint32_t items = pic_u32(s, exth + 8, true);
        uint64_t p = exth + 12;
        for (uint32_t i = 0; i < items && i < 1000; i++) {
            uint32_t type = pic_u32(s, p, true), len = pic_u32(s, p + 4, true);
            if (len < 8) break;
            if (type == 201 && len >= 12) cover = pic_u32(s, p + 8, true);
            p += len;
        }
    }
    if (first >= n) return false;
    Found big = { 0 };
    for (uint32_t i = first; i < n && i < first + 2000; i++) {
        uint64_t from = pic_u32(s, 78 + i * 8ull, true), to = i + 1 < n ? pic_u32(s, 78 + (i + 1) * 8ull, true) : s->size;
        if (to <= from || to > s->size) continue;
        Found f = { from, to - from, 0, 0 };
        if (cover != UINT32_MAX && i == first + cover && put_found(s, &f, 0, o)) return true;
        if (jpeg_at(s, from, &f, false) && (int64_t)f.w * f.h > (int64_t)big.w * big.h) { big = f; big.len = to - from; }
    }
    return big.len && put_found(s, &big, 0, o);
}

/* ---- icons, scenes, drawings, printer files -------------------------------------------------------------------------- */

static bool icns_plane(const uint8_t *d, size_t n, uint8_t *rgba, int count) {   /* red, then green, then blue, each packed */
    size_t at = 0;
    for (int c = 0; c < 3; c++)
        for (int i = 0; i < count;) {
            if (at >= n) return false;
            int v = d[at++], run = v < 128 ? v + 1 : v - 125;
            if (at + (size_t)(v < 128 ? run : 1) > n) return false;
            for (int k = 0; k < run; k++, i++) if (i < count) rgba[i * 4 + c] = d[at + (size_t)(v < 128 ? k : 0)];
            at += (size_t)(v < 128 ? run : 1);
        }
    return true;
}

static bool icns(PicSrc *s, PicOut *o) {
    static const struct { uint32_t colour, mask; int edge; } old[] = {
        { 0x69743332, 0x74386D6B, 128 }, { 0x69683332, 0x68386D6B, 48 }, { 0x696C3332, 0x6C386D6B, 32 }, { 0x69733332, 0x73386D6B, 16 } };
    Found best = { 0 }, part[4] = { 0 }, mask[4] = { 0 };
    if (pic_u32(s, 0, true) != 0x69636E73) return false;
    for (uint64_t p = 8, i = 0; i < 200 && p + 8 < s->size; i++) {
        uint32_t type = pic_u32(s, p, true), len = pic_u32(s, p + 4, true);
        if (len < 8 || len > s->size - p) break;
        Found f = { 0 };
        if (png_at(s, p + 8, &f) && f.w > best.w) best = f;
        for (int k = 0; k < 4; k++) {
            if (type == old[k].colour) part[k] = (Found){ p + 8, len - 8, 0, 0 };
            if (type == old[k].mask) mask[k] = (Found){ p + 8, len - 8, 0, 0 };
        }
        p += len;
    }
    if (best.w && put_found(s, &best, 0, o)) return true;
    for (int k = 0; k < 4; k++) {
        int count = old[k].edge * old[k].edge;
        if (!part[k].len) continue;
        uint8_t *d = pic_load(s, part[k].off, part[k].len), *px = malloc((size_t)count * 4);
        uint8_t *m = mask[k].len >= (uint64_t)count ? pic_load(s, mask[k].off, (uint64_t)count) : NULL;
        size_t skip = k == 0 && part[k].len > 4 ? 4 : 0;
        bool ok = d && px && icns_plane(d + skip, (size_t)part[k].len - skip, px, count);
        for (int i = 0; ok && i < count; i++) px[i * 4 + 3] = m ? m[i] : 255;
        ok = ok && pic_put_rgba(o, px, old[k].edge, old[k].edge);
        free(d), free(px), free(m);
        if (ok) return true;
    }
    return false;
}

/* A cursor is an icon with a different type number. The system reads the icon. */
static bool cursor(PicSrc *s, PicOut *o) {
    if (pic_u32(s, 0, false) != 0x00020000 || s->size > 16 << 20) return false;
    uint32_t n = pic_u16(s, 4, false), best = 0;
    int edge = 0;
    for (uint32_t i = 0; i < n && i < 64; i++) {
        int w = pic_u8(s, 6 + i * 16ull);
        if (!w) w = 256;
        if (w > edge) edge = w, best = i;
    }
    uint64_t len = pic_u32(s, 6 + best * 16ull + 8, false), off = pic_u32(s, 6 + best * 16ull + 12, false);
    Found f = { off, len, 0, 0 };
    if (png_at(s, off, &f)) return put_found(s, &f, 0, o);
    uint8_t *d = pic_load(s, off, len);
    if (!d || len < 40) { free(d); return false; }
    int w = d[4] | d[5] << 8, h = (d[8] | d[9] << 8) / 2, bits = d[14] | d[15] << 8;
    size_t colours = bits <= 8 ? (size_t)1 << bits : 0, row = ((size_t)w * bits + 31) / 32 * 4, mrow = ((size_t)w + 31) / 32 * 4;
    size_t px0 = 40 + colours * 4, m0 = px0 + row * h;
    uint8_t *px = w > 0 && h > 0 && w <= 512 && h <= 512 && m0 + mrow * h <= len ? calloc((size_t)w * h, 4) : NULL;
    bool alpha = false;
    for (int y = 0; px && y < h; y++)
        for (int x = 0; x < w; x++) {
            const uint8_t *r = d + px0 + row * (h - 1 - y), *c;
            uint8_t *q = px + ((size_t)y * w + x) * 4;
            if (bits <= 8) c = d + 40 + 4 * (size_t)(r[(size_t)x * bits / 8] >> (8 - bits - x * bits % 8) & ((1 << bits) - 1));
            else c = r + (size_t)x * bits / 8;
            q[0] = c[2], q[1] = c[1], q[2] = c[0], q[3] = bits == 32 ? c[3] : 0;
            alpha = alpha || q[3];
        }
    for (int y = 0; px && !alpha && y < h; y++)
        for (int x = 0; x < w; x++) px[((size_t)y * w + x) * 4 + 3] = d[m0 + mrow * (h - 1 - y) + x / 8] >> (7 - x % 8) & 1 ? 0 : 255;
    bool ok = px && (bits == 1 || bits == 4 || bits == 8 || bits == 24 || bits == 32) && pic_put_rgba(o, px, w, h);
    free(px), free(d);
    return ok;
}

/* Blender puts a small picture of the scene near the start: a block with the name TEST. */
static bool blend(PicSrc *s, PicOut *o) {
    uint8_t *mem = NULL;
    size_t have = 0;
    uint8_t h[12];
    if (!pic_read(s, 0, h, sizeof h)) return false;
    if (h[0] == 0x1F && h[1] == 0x8B) {              /* an old packed file: its first 2 MB are enough */
        size_t in = s->size > 4 << 20 ? 4 << 20 : (size_t)s->size, out = 2 << 20;
        uint8_t *z = pic_load(s, 0, in);
        tinfl_decompressor *t = malloc(sizeof *t);
        mem = malloc(out);
        if (z && t && mem && in > 18 && !z[3]) {
            size_t used = in - 10;
            tinfl_init(t);
            tinfl_decompress(t, z + 10, &used, mem, mem, &out, TINFL_FLAG_HAS_MORE_INPUT | TINFL_FLAG_USING_NON_WRAPPING_OUTPUT_BUF);
            have = out;
        }
        free(z), free(t);
        if (have < 12) { free(mem); return false; }
        memcpy(h, mem, 12);
    }
#define B32(at) (mem ? ((at) + 4 <= have ? (uint32_t)mem[at] | (uint32_t)mem[(at) + 1] << 8 | (uint32_t)mem[(at) + 2] << 16 | (uint32_t)mem[(at) + 3] << 24 : 0) \
                     : pic_u32(s, at, false))
    bool ok = false;
    if (!memcmp(h, "BLENDER", 7)) {
        bool wide = h[7] == '1' && h[8] == '7';      /* the header of Blender 5 */
        size_t p = wide ? 17 : 12, block = wide ? 32 : h[7] == '_' ? 20 : 24;
        for (int i = 0; i < 64; i++) {
            uint32_t code = B32(p), len = B32(p + (wide ? 16 : 4));
            if (code == 0x54534554 && len > 8) {
                uint32_t w = B32(p + block), hh = B32(p + block + 4);
                size_t bytes = (size_t)w * hh * 4, at = p + block + 8;
                if (!w || !hh || w > 4096 || hh > 4096 || bytes + 8 > len || (mem && at + bytes > have)) break;
                uint8_t *px = mem ? malloc(bytes) : pic_load(s, at, bytes);
                if (px && mem) memcpy(px, mem + at, bytes);
                for (uint32_t y = 0; px && y < hh / 2; y++)   /* from the bottom to the top */
                    for (uint32_t x = 0; x < w * 4; x++) {
                        uint8_t *a = px + (size_t)y * w * 4 + x, *b = px + (size_t)(hh - 1 - y) * w * 4 + x, v = *a;
                        *a = *b, *b = v;
                    }
                ok = px && pic_put_rgba(o, px, (int)w, (int)hh);
                free(px);
                break;
            }
            if (!code || code == 0x42444E45) break;
            p += block + len;
        }
    }
#undef B32
    free(mem);
    return ok;
}

/* The preview that Adobe programs put as text into the XMP data. */
static bool xmp_thumb(PicSrc *s, PicOut *o) {
    static const char key[] = "xmpGImg:image>";
    for (uint64_t p = 0; p < s->size;) {
        if (!window(s, p)) return false;
        const uint8_t *b = s->win + (p - s->at), *hit = memchr(b, 'x', (size_t)(s->at + s->got - p));
        if (!hit) { p = s->at + s->got; continue; }
        p += (uint64_t)(hit - b);
        char w[sizeof key] = "";
        if (!pic_read(s, p, w, sizeof key - 1)) return false;
        if (memcmp(w, key, sizeof key - 1)) { p++; continue; }
        p += sizeof key - 1;
        size_t n = s->size - p > 1 << 20 ? 1 << 20 : (size_t)(s->size - p), bytes;
        char *t = (char *)pic_load(s, p, n);
        if (!t) return false;
        uint8_t *jpg = pic_base64(t, strcspn(t, "<"), &bytes);
        bool ok = pic_put_file(o, jpg, bytes, 0);
        free(jpg), free(t);
        return ok;
    }
    return false;
}

static bool pdf_page(PicSrc *s, PicOut *o) {
    int w, h;
    uint8_t *px = plat_pdf_picture(s->f, s->size, PIC_EDGE * 5 / 8, &w, &h);
    bool ok = px && pic_put_rgba(o, px, w, h);
    free(px);
    return ok;
}

static bool drawing(PicSrc *s, PicOut *o) {          /* AI, EPS and InDesign */
    for (uint64_t p = 0; p < 1024 && p + 5 < s->size; p++)
        if (pic_u32(s, p, true) == 0x25504446) { if (pdf_page(s, o)) return true; break; }   /* %PDF */
    if (pic_u32(s, 0, true) == 0xC5D0D3C6) {         /* EPS with a TIFF picture */
        uint32_t off = pic_u32(s, 20, false), len = pic_u32(s, 24, false);
        uint8_t *b = len ? pic_load(s, off, len) : NULL;
        if (b && len > 8 && (!memcmp(b, "II*", 3) || !memcmp(b, "MM\0", 3))) {
            o->ok = plat_file_write_all(o->f, b, len);
            free(b);
            return o->ok;
        }
        free(b);
    }
    return xmp_thumb(s, o) || put_largest(s, o);
}

/* A slicer writes a picture of the part as text into the first comments. */
static bool gcode(PicSrc *s, PicOut *o) {
    size_t n = s->size > 4 << 20 ? 4 << 20 : (size_t)s->size;
    char *t = (char *)pic_load(s, 0, n), *best = NULL;
    int edge = 0;
    for (char *p = t; p && (p = strstr(p, "thumbnail")) != NULL; p++) {
        int w, h;
        if (!strncmp(p, "thumbnail_QOI", 13)) continue;   /* nothing here reads QOI. A PNG or JPEG can be in the same file */
        char *at = strstr(p, "begin ");
        if (at && at - p < 24 && sscanf(at + 6, "%d%*c%d", &w, &h) == 2 && w > edge) edge = w, best = at;
    }
    bool ok = false;
    if (best && (best = strchr(best, '\n')) != NULL) {
        char *end = strstr(best, "thumbnail");
        size_t bytes;
        uint8_t *b = pic_base64(best, end ? (size_t)(end - best) : 0, &bytes);
        ok = pic_put_file(o, b, bytes, 0);
        free(b);
    }
    free(t);
    return ok;
}

static bool hdr(PicSrc *s, PicOut *o) {
    int w, h;
    uint8_t *b = pic_load(s, 0, s->size), *px = b ? pic_decode(b, (size_t)s->size, &w, &h) : NULL;
    bool ok = px && pic_put_rgba(o, px, w, h);
    free(px), free(b);
    return ok;
}

/* ---- fonts ---------------------------------------------------------------------------------------------------------- */

/* A WOFF file is a font with packed tables. */
static uint8_t *unwoff(const uint8_t *d, size_t n, size_t *out_n) {
#define W16(p) ((uint32_t)(p)[0] << 8 | (p)[1])
#define W32(p) (W16(p) << 16 | W16((p) + 2))
    if (n < 44) return NULL;
    uint32_t tables = W16(d + 12);
    size_t need = 12 + tables * 16ull;
    if (!tables || tables > 200 || 44 + tables * 20ull > n) return NULL;
    for (uint32_t i = 0; i < tables; i++) need += ((size_t)W32(d + 44 + i * 20 + 12) + 3) & ~(size_t)3;
    if (need > 128 << 20) return NULL;
    uint8_t *f = calloc(1, need);
    if (!f) return NULL;
    memcpy(f, d + 4, 4);
    f[4] = (uint8_t)(tables >> 8), f[5] = (uint8_t)tables;
    size_t at = 12 + tables * 16ull;
    for (uint32_t i = 0; i < tables; i++) {
        const uint8_t *e = d + 44 + i * 20;
        uint32_t off = W32(e + 4), packed = W32(e + 8), len = W32(e + 12);
        uint8_t *t = f + 12 + i * 16;
        memcpy(t, e, 4), memcpy(t + 4, e + 16, 4), memcpy(t + 12, e + 12, 4);
        t[8] = (uint8_t)(at >> 24), t[9] = (uint8_t)(at >> 16), t[10] = (uint8_t)(at >> 8), t[11] = (uint8_t)at;
        if (off > n || packed > n - off || packed > len) { free(f); return NULL; }
        if (packed == len) memcpy(f + at, d + off, len);
        else {
            if (tinfl_decompress_mem_to_mem(f + at, len, d + off, packed, TINFL_FLAG_PARSE_ZLIB_HEADER) != len) { free(f); return NULL; }
        }
        at += ((size_t)len + 3) & ~(size_t)3;
    }
#undef W16
#undef W32
    *out_n = need;
    return f;
}

typedef struct Sheet { uint8_t *px; int w, h; } Sheet;

static float glyph(const stbtt_fontinfo *f, Sheet *p, int g, float x, float y, float scale) {
    int adv, lsb, x0, y0, x1, y1;
    stbtt_GetGlyphHMetrics(f, g, &adv, &lsb);
    stbtt_GetGlyphBitmapBox(f, g, scale, scale, &x0, &y0, &x1, &y1);
    int w = x1 - x0, h = y1 - y0;
    if (w > 0 && h > 0 && w < 2000 && h < 2000) {
        uint8_t *b = calloc((size_t)w, (size_t)h);
        if (b) stbtt_MakeGlyphBitmap(f, b, w, h, w, scale, scale, g);
        for (int yy = 0; b && yy < h; yy++)
            for (int xx = 0; xx < w; xx++) {
                int px = (int)x + x0 + xx, py = (int)y + y0 + yy, v = b[yy * w + xx];
                if (px < 0 || py < 0 || px >= p->w || py >= p->h || !v) continue;
                uint8_t *d = p->px + ((size_t)py * p->w + px) * 4;
                for (int k = 0; k < 3; k++) d[k] = (uint8_t)(d[k] + (30 - d[k]) * v / 255);
            }
        free(b);
    }
    return adv * scale;
}

static void words(const stbtt_fontinfo *f, Sheet *p, const char *t, float x, float y, float px) {
    float scale = stbtt_ScaleForPixelHeight(f, px), wide = 0;
    for (const char *c = t; *c; c++) { int a, l; stbtt_GetCodepointHMetrics(f, *c, &a, &l); wide += a * scale; }
    if (wide > p->w - 2 * x) scale *= (p->w - 2 * x) / wide;
    for (; *t; t++) x += glyph(f, p, stbtt_FindGlyphIndex(f, *t), x, y, scale);
}

static bool font(PicSrc *s, PicOut *o) {
    size_t n = (size_t)s->size;
    uint8_t *d = s->size < 256 << 20 ? pic_load(s, 0, s->size) : NULL;
    if (d && n > 44 && !memcmp(d, "wOFF", 4)) {
        uint8_t *f = unwoff(d, n, &n);
        free(d);
        d = f;
    }
    stbtt_fontinfo f;
    int start = d && n > 12 ? stbtt_GetFontOffsetForIndex(d, 0) : -1;
    if (start < 0 || !stbtt_InitFont(&f, d, start)) { free(d); return false; }
    Sheet p = { malloc(960 * 720 * 4), 960, 720 };
    if (p.px) {
        for (size_t i = 0; i < (size_t)p.w * p.h; i++) p.px[i * 4] = 250, p.px[i * 4 + 1] = 250, p.px[i * 4 + 2] = 248, p.px[i * 4 + 3] = 255;
        if (stbtt_FindGlyphIndex(&f, 'A') && stbtt_FindGlyphIndex(&f, 'g')) {
            words(&f, &p, "Aa Bb Cc", 60, 260, 230);
            words(&f, &p, "ABCDEFGHIJKLMNOPQRSTUVWXYZ", 60, 400, 72);
            words(&f, &p, "abcdefghijklmnopqrstuvwxyz", 60, 500, 72);
            words(&f, &p, "0123456789 &@?!%$", 60, 610, 90);
        } else {                                     /* a font of symbols, or of a different script: its first shapes */
            float scale = stbtt_ScaleForPixelHeight(&f, 110);
            int shown = 0;
            for (int g = 1; g < f.numGlyphs && g < 4000 && shown < 24; g++) {
                int x0, y0, x1, y1;
                if (!stbtt_GetGlyphBox(&f, g, &x0, &y0, &x1, &y1) || x1 <= x0) continue;
                glyph(&f, &p, g, 70 + (float)(shown % 6) * 142 - x0 * scale, 150 + (float)(shown / 6) * 165, scale);
                shown++;
            }
        }
    }
    bool ok = p.px && pic_put_rgba(o, p.px, p.w, p.h);
    free(p.px), free(d);
    return ok;
}

/* ---- the choice ------------------------------------------------------------------------------------------------------ */

static bool one_of(const char *list, const char *ext) {
    char w[20];
    snprintf(w, sizeof w, " %.16s ", ext);
    return strstr(list, w) != NULL;
}

static bool make(PicSrc *s, const char *ext, PicOut *o) {
    uint32_t head = pic_u32(s, 0, true);
    bool zip = head == 0x504B0304;
    if (one_of(" pdf ", ext)) return pdf_page(s, o);
    if (one_of(" psd psb xcf ase aseprite ", ext)) return pic_layers(s, ext, o);
    if (one_of(" stl obj ply off glb gltf ", ext)) return pic_model(s, ext, o);
    if (one_of(" ttf otf ttc otc woff ", ext)) return font(s, o);
    if (one_of(" ai ait eps epsf indd indt ", ext)) return drawing(s, o);
    if (one_of(" mobi azw azw3 prc ", ext)) return mobi(s, o);
    if (!strcmp(ext, "icns")) return icns(s, o);
    if (!strcmp(ext, "cur")) return cursor(s, o);
    if (one_of(" blend blend1 ", ext)) return blend(s, o);
    if (one_of(" gcode gco ", ext)) return gcode(s, o);
    if (!strcmp(ext, "hdr")) return hdr(s, o);
    if (!strcmp(ext, "cbt")) return comic_tar(s, o);
    if (!strcmp(ext, "fb2")) {
        char *xml = s->size < 128 << 20 ? (char *)pic_load(s, 0, s->size) : NULL;
        bool ok = xml && fiction_book(xml, (size_t)s->size, o);
        free(xml);
        return ok;
    }
    if (zip) return from_zip(s, ext, o) || (!strcmp(ext, "skp") && put_largest(s, o));
    if (one_of(" afphoto afdesign afpub af skp dwg rvt rfa rte sldprt sldasm slddrw cdr cdt fig key ", ext)) return put_largest(s, o);
    return raw_photo(s, o);                          /* all that is left is RAW */
}

int doc_pic(const wchar_t *path, const wchar_t *dest) {
    static PicSrc s;
    char ext[17] = "";
    const wchar_t *dot = wcsrchr(path, L'.');
    for (int i = 0; dot && dot[i + 1] && i < 16; i++) ext[i] = dot[i + 1] < 127 ? low((char)dot[i + 1]) : '?';
    PlatStat st;
    if (!plat_stat(path, &st) || (st.attrs & (PLAT_ATTR_DIRECTORY | PLAT_ATTR_OFFLINE | PLAT_ATTR_RECALL_ON_OPEN |
                                              PLAT_ATTR_RECALL_ON_DATA_ACCESS))) return 1;
    s.f = plat_file_open(path, PLAT_OPEN_READ | PLAT_SHARE_ALL);
    s.path = path;
    s.size = st.size;
    PicOut o = { s.f ? plat_file_open(dest, PLAT_OPEN_WRITE | PLAT_CREATE_NEW) : NULL, false };
    bool ok = o.f && s.size > 8 && make(&s, ext, &o) && o.ok;
    if (o.f) plat_file_close(o.f);
    if (s.f) plat_file_close(s.f);
    return ok ? 0 : 2;
}
