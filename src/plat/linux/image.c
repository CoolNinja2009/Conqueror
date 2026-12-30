/* image.c: pictures with stb (image.h), and the image part of plat_quick.h. */
#include "image.h"

#include <errno.h>
#include <math.h>

#include "../plat_quick.h"

#if defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wsign-compare"
#pragma GCC diagnostic ignored "-Wshadow"
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"
#pragma GCC diagnostic ignored "-Wpedantic"
#endif
#define STBI_NO_HDR
#define STBI_NO_LINEAR
#define STB_IMAGE_STATIC
#define STB_IMAGE_IMPLEMENTATION
#include "stb_image.h"
#define STB_IMAGE_WRITE_STATIC
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "stb_image_write.h"
#if defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

unsigned char *lx_image_decode(const void *data, size_t n, int *w, int *h) {
    int c;
    if (n > INT_MAX || !stbi_info_from_memory(data, (int)n, w, h, &c) || (int64_t)*w * *h > 400000000) return NULL;
    return stbi_load_from_memory(data, (int)n, w, h, &c, 4);
}

static void *read_all(const char *path, size_t *n) {
    int fd = open(path, O_RDONLY | O_CLOEXEC | O_NONBLOCK);
    struct stat st;
    if (fd < 0) { px_errno(); return NULL; }
    char *b = NULL;
    if (fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_size > 0 && st.st_size < 1 << 30 && (b = malloc((size_t)st.st_size)) != NULL) {
        size_t k = 0;
        for (ssize_t r; k < (size_t)st.st_size && (r = read(fd, b + k, (size_t)st.st_size - k)) > 0; ) k += (size_t)r;
        *n = k;
    } else px_fail(PLAT_ERR_INVALID_DATA);
    close(fd);
    return b;
}

unsigned char *lx_image_load(const char *path, int *w, int *h) {
    size_t n;
    void *b = read_all(path, &n);
    unsigned char *px = b ? lx_image_decode(b, n, w, h) : NULL;
    free(b);
    return px;
}

typedef struct Out { char *p; size_t n, cap; bool failed; } Out;
static void put(void *user, void *data, int size) {
    Out *o = user;
    if (o->failed || size <= 0) return;
    if (o->n + (size_t)size > o->cap) {
        size_t cap = o->cap ? o->cap : 65536;
        while (cap < o->n + (size_t)size) cap *= 2;
        char *m = realloc(o->p, cap);
        if (!m) { o->failed = true; return; }
        o->p = m;
        o->cap = cap;
    }
    memcpy(o->p + o->n, data, (size_t)size);
    o->n += (size_t)size;
}
void *lx_png_encode(const unsigned char *rgba, int w, int h, uint32_t *n) {
    Out o = { 0 };
    if (!stbi_write_png_to_func(put, &o, w, h, 4, rgba, w * 4) || o.failed) { free(o.p); return NULL; }
    *n = (uint32_t)o.n;
    return o.p;
}
void *lx_to_png(const void *data, size_t n, uint32_t *count) {
    int w, h;
    unsigned char *px = lx_image_decode(data, n, &w, &h);
    void *p = px ? lx_png_encode(px, w, h, count) : NULL;
    free(px);
    return p;
}
/* The part of the source that one pixel of the result covers: from..to. A larger picture takes two pixels in proportion. */
typedef struct Part { float from, to; } Part;
static Part *parts(int n, int out) {
    Part *p = malloc((size_t)out * sizeof *p);
    float k = (float)n / (float)out, r = k > 1 ? k / 2 : .5f;
    for (int i = 0; p && i < out; i++) { float c = ((float)i + .5f) * k; p[i] = (Part){ c - r, c + r }; }
    return p;
}
static void blend(float *o, const float *s, size_t step, const Part *p, int n) {
    float sum = 0;
    o[0] = o[1] = o[2] = o[3] = 0;
    for (int i = (int)floorf(p->from); (float)i < p->to; i++) {
        float w = fminf(p->to, (float)i + 1) - fmaxf(p->from, (float)i);
        if (w <= 0) continue;
        const float *v = s + (size_t)(i < 0 ? 0 : i >= n ? n - 1 : i) * step;
        for (int c = 0; c < 4; c++) o[c] += v[c] * w;
        sum += w;
    }
    for (int c = 0; c < 4; c++) o[c] /= sum;
}

unsigned char *lx_image_scale(const unsigned char *rgba, int w, int h, int nw, int nh) {
    unsigned char *out = malloc((size_t)nw * (size_t)nh * 4);
    float *mid = malloc((size_t)nw * (size_t)h * 4 * sizeof *mid), *pre = malloc((size_t)w * 4 * sizeof *pre);
    Part *px = parts(w, nw), *py = parts(h, nh);
    float light[256];
    for (int i = 0; i < 256; i++) light[i] = powf((float)i / 255, 2.2f);
    if (out && mid && pre && px && py) {
        for (int y = 0; y < h; y++) {                                 /* the rows, in linear light, with the alpha in the colour */
            const unsigned char *s = rgba + (size_t)y * (size_t)w * 4;
            for (int x = 0; x < w; x++) {
                float a = (float)s[x * 4 + 3] / 255;
                for (int c = 0; c < 3; c++) pre[x * 4 + c] = light[s[x * 4 + c]] * a;
                pre[x * 4 + 3] = a;
            }
            for (int x = 0; x < nw; x++) blend(mid + ((size_t)y * (size_t)nw + (size_t)x) * 4, pre, 4, &px[x], w);
        }
        for (int y = 0; y < nh; y++)
            for (int x = 0; x < nw; x++) {
                float v[4];
                unsigned char *o = out + ((size_t)y * (size_t)nw + (size_t)x) * 4;
                blend(v, mid + x * 4, (size_t)nw * 4, &py[y], h);
                for (int c = 0; c < 3; c++) o[c] = (unsigned char)(v[3] > 0 ? powf(fminf(v[c] / v[3], 1), 1 / 2.2f) * 255 + .5f : 0);
                o[3] = (unsigned char)(fminf(v[3], 1) * 255 + .5f);
            }
    } else { free(out); out = NULL; }
    free(mid);
    free(pre);
    free(px);
    free(py);
    return out;
}

/* ---- EXIF ---- */

static bool find_app1(const unsigned char *d, size_t n, size_t *at, size_t *len) {
    if (n < 4 || d[0] != 0xFF || d[1] != 0xD8) return false;
    for (size_t i = 2; i + 4 <= n && d[i] == 0xFF; ) {
        unsigned m = d[i + 1];
        size_t k = (size_t)d[i + 2] << 8 | d[i + 3];
        if (m == 0xDA || k < 2 || i + 2 + k > n) return false;
        if (m == 0xE1 && k > 8 && !memcmp(d + i + 4, "Exif\0\0", 6)) { *at = i; *len = k + 2; return true; }
        i += 2 + k;
    }
    return false;
}
static size_t turn_at(const unsigned char *d, size_t n, bool *big) {
    size_t at, len;
    if (!find_app1(d, n, &at, &len) || len < 24) return 0;
    const unsigned char *t = d + at + 10;
    size_t k = len - 10;
    *big = t[0] == 'M';
#define U16(o) (*big ? (unsigned)(t[o] << 8 | t[(o) + 1]) : (unsigned)(t[(o) + 1] << 8 | t[o]))
#define U32(o) (*big ? U16(o) << 16 | U16((o) + 2) : U16((o) + 2) << 16 | U16(o))
    size_t ifd = U32(4);
    if (ifd + 2 > k) return 0;
    unsigned c = U16(ifd);
    for (unsigned i = 0; i < c; i++) {
        size_t e = ifd + 2 + i * 12;
        if (e + 12 > k) return 0;
        if (U16(e) == 0x112) return at + 10 + e + 8;
    }
    return 0;
}
int lx_jpeg_turn(const unsigned char *d, size_t n) {
    bool big = false;
    size_t at = turn_at(d, n, &big);
    int v = at ? (big ? d[at] << 8 | d[at + 1] : d[at + 1] << 8 | d[at]) : 1;
    return v >= 1 && v <= 8 ? v : 1;
}

static unsigned char *turned(unsigned char *px, int *w, int *h, int turn) {
    if (turn <= 1) return px;
    int a = *w, b = *h, nw = turn > 4 ? b : a, nh = turn > 4 ? a : b;
    uint32_t *out = malloc((size_t)a * (size_t)b * 4), *in = (uint32_t *)(void *)px;
    if (!out) return px;
    for (int y = 0; y < nh; y++)
        for (int x = 0; x < nw; x++) {
            int sx, sy;
            switch (turn) {
            case 2: sx = a - 1 - x; sy = y; break;
            case 3: sx = a - 1 - x; sy = b - 1 - y; break;
            case 4: sx = x; sy = b - 1 - y; break;
            case 5: sx = y; sy = x; break;
            case 6: sx = y; sy = b - 1 - x; break;
            case 7: sx = a - 1 - y; sy = b - 1 - x; break;
            default: sx = a - 1 - y; sy = x; break;
            }
            out[(size_t)y * (size_t)nw + (size_t)x] = in[(size_t)sy * (size_t)a + (size_t)sx];
        }
    free(px);
    *w = nw;
    *h = nh;
    return (unsigned char *)out;
}

/* The size from the first directory of a TIFF file, which stb_image does not read. */
static uint32_t tiff_num(const unsigned char *p, int n, bool big) {
    uint32_t v = 0;
    for (int i = 0; i < n; i++) v |= (uint32_t)p[big ? n - 1 - i : i] << (8 * i);
    return v;
}
static bool tiff_size(const unsigned char *d, size_t n, int *w, int *h) {
    if (n < 8 || (memcmp(d, "II*\0", 4) && memcmp(d, "MM\0*", 4))) return false;
    bool big = d[0] == 'M';
    uint32_t at = tiff_num(d + 4, 4, big), size[2] = { 0, 0 };
    if (at > n - 2) return false;
    uint32_t count = tiff_num(d + at, 2, big);
    for (uint32_t i = 0; i < count && at + 2 + (i + 1) * 12 <= n; i++) {
        const unsigned char *e = d + at + 2 + i * 12;
        uint32_t tag = tiff_num(e, 2, big), type = tiff_num(e + 2, 2, big);
        if (tag == 256 || tag == 257) size[tag - 256] = tiff_num(e + 8, type == 3 ? 2 : 4, big);
    }
    if (!size[0] || !size[1] || size[0] > INT32_MAX || size[1] > INT32_MAX) return false;
    *w = (int)size[0];
    *h = (int)size[1];
    return true;
}

bool plat_image_size(const PlatChar *path, int *w, int *h) {
    char *p = px_u8(path);
    size_t n = 0;
    int c;
    unsigned char *d = p ? read_all(p, &n) : NULL;
    bool ok = d && (stbi_info_from_memory(d, (int)n, w, h, &c) || tiff_size(d, n, w, h));
    if (ok && lx_jpeg_turn(d, n) > 4) { int t = *w; *w = *h; *h = t; }
    free(d);
    free(p);
    return ok || px_fail(PLAT_ERR_INVALID_DATA);
}

/* An uncompressed TIFF with alpha. */
static bool write_tiff(Out *o, const unsigned char *px, int w, int h) {
    uint32_t data = 8, size = (uint32_t)w * (uint32_t)h * 4, bits = data + size, ifd = bits + 8;
    const struct { uint16_t tag, type; uint32_t count, value; } e[] = {
        { 256, 4, 1, (uint32_t)w }, { 257, 4, 1, (uint32_t)h }, { 258, 3, 4, bits }, { 259, 3, 1, 1 }, { 262, 3, 1, 2 }, { 273, 4, 1, data },
        { 277, 3, 1, 4 }, { 278, 4, 1, (uint32_t)h }, { 279, 4, 1, size }, { 338, 3, 1, 2 } };
    uint16_t eight[4] = { 8, 8, 8, 8 }, count = sizeof e / sizeof e[0];
    uint32_t zero = 0;
    put(o, "II*\0", 4);
    put(o, &ifd, 4);
    for (int y = 0; y < h; y++) put(o, (void *)(uintptr_t)(px + (size_t)y * (size_t)w * 4), w * 4);
    put(o, eight, 8);
    put(o, &count, 2);
    for (int i = 0; i < count; i++) { put(o, (void *)(uintptr_t)&e[i].tag, 2); put(o, (void *)(uintptr_t)&e[i].type, 2); put(o, (void *)(uintptr_t)&e[i].count, 4); put(o, (void *)(uintptr_t)&e[i].value, 4); }
    put(o, &zero, 4);
    return !o->failed;
}

/* A GIF with one frame: 6 levels for each colour, and one transparent colour. */
static bool write_gif(Out *o, const unsigned char *px, int w, int h) {
    unsigned char head[13] = { 'G', 'I', 'F', '8', '9', 'a', (unsigned char)w, (unsigned char)(w >> 8), (unsigned char)h, (unsigned char)(h >> 8), 0xF7, 0, 0 }, pal[768] = { 0 };
    for (int i = 0; i < 216; i++) { pal[i * 3] = (unsigned char)(i / 36 * 51); pal[i * 3 + 1] = (unsigned char)(i / 6 % 6 * 51); pal[i * 3 + 2] = (unsigned char)(i % 6 * 51); }
    unsigned char ctl[8] = { 0x21, 0xF9, 4, 1, 0, 0, 216, 0 }, img[10] = { 0x2C, 0, 0, 0, 0, (unsigned char)w, (unsigned char)(w >> 8), (unsigned char)h, (unsigned char)(h >> 8), 0 }, eight = 8;
    put(o, head, 13); put(o, pal, 768); put(o, ctl, 8); put(o, img, 10); put(o, &eight, 1);
    int16_t *next = malloc(4096 * 256 * sizeof *next);
    if (!next) return false;
    memset(next, -1, 4096 * 256 * sizeof *next);
    unsigned char block[256];
    int bn = 0, bits = 0, width = 9, codes = 258, cur = -1;
    uint32_t acc = 0;
#define CODE(c) do { acc |= (uint32_t)(c) << bits; bits += width; while (bits >= 8) { block[1 + bn++] = (unsigned char)acc; acc >>= 8; bits -= 8; if (bn == 255) { block[0] = 255; put(o, block, 256); bn = 0; } } } while (0)
    CODE(256);
    static const int bayer[4][4] = { { 0, 8, 2, 10 }, { 12, 4, 14, 6 }, { 3, 11, 1, 9 }, { 15, 7, 13, 5 } };
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            const unsigned char *p = px + ((size_t)y * (size_t)w + (size_t)x) * 4;
            int d = bayer[y & 3][x & 3] * 3 + 1, c = 216;
            if (p[3] >= 128) c = (p[0] + d) / 51 * 36 + (p[1] + d) / 51 * 6 + (p[2] + d) / 51;
            if (c > 216) c = 215;
            if (cur < 0) { cur = c; continue; }
            int n = next[cur * 256 + c];
            if (n >= 0) { cur = n; continue; }
            CODE(cur);
            if (codes < 4096) {
                next[cur * 256 + c] = (int16_t)codes;
                if (codes == 1 << width && width < 12) width++;
                codes++;
            } else {
                CODE(256);
                memset(next, -1, 4096 * 256 * sizeof *next);
                width = 9;
                codes = 258;
            }
            cur = c;
        }
    if (cur >= 0) CODE(cur);
    CODE(257);
    if (bits) { block[1 + bn++] = (unsigned char)acc; }
    if (bn) { block[0] = (unsigned char)bn; put(o, block, bn + 1); }
    unsigned char end[2] = { 0, 0x3B };
    put(o, end, 2);
    free(next);
    return !o->failed;
}

bool plat_image_write(const PlatChar *src, const PlatChar *dst, PlatImageFormat format, int w, int h, int quality) {
    char *s = px_u8(src), *d = px_u8(dst);
    size_t n = 0;
    int iw = 0, ih = 0;
    bool ok = false;
    unsigned char *file = s && d && w > 0 && h > 0 ? read_all(s, &n) : NULL, *px = file ? lx_image_decode(file, n, &iw, &ih) : NULL;
    Out o = { 0 };
    if (px) {
        px = turned(px, &iw, &ih, lx_jpeg_turn(file, n));
        if (iw != w || ih != h) {
            unsigned char *z = lx_image_scale(px, iw, ih, w, h);
            free(px);
            px = z;
        }
    }
    if (px) {
        if (format == PLAT_IMG_JPEG || format == PLAT_IMG_BMP)      /* no alpha: white below it */
            for (size_t i = 0; i < (size_t)w * (size_t)h; i++) {
                unsigned char *p = px + i * 4;
                for (int c = 0; c < 3; c++) p[c] = (unsigned char)((p[c] * p[3] + 255 * (255 - p[3])) / 255);
                p[3] = 255;
            }
        switch (format) {
        case PLAT_IMG_JPEG: ok = stbi_write_jpg_to_func(put, &o, w, h, 4, px, quality > 0 ? quality : 90) != 0; break;
        case PLAT_IMG_PNG:  ok = stbi_write_png_to_func(put, &o, w, h, 4, px, w * 4) != 0; break;
        case PLAT_IMG_BMP:  ok = stbi_write_bmp_to_func(put, &o, w, h, 4, px) != 0; break;
        case PLAT_IMG_TIFF: ok = write_tiff(&o, px, w, h); break;
        case PLAT_IMG_GIF:  ok = w < 65536 && h < 65536 && write_gif(&o, px, w, h); break;
        }
        ok = ok && !o.failed;
        size_t at, len;
        unsigned char *app = NULL;
        if (ok && format == PLAT_IMG_JPEG && find_app1(file, n, &at, &len) && (app = malloc(len)) != NULL) {
            /* the EXIF block goes along, with the turn set to "none": the pixels are turned now */
            bool big = false;
            size_t t = turn_at(file, n, &big);
            memcpy(app, file + at, len);
            if (t) { app[t - at] = big ? 0 : 1; app[t - at + 1] = big ? 1 : 0; }
        } else len = 0;
        int fd = ok ? open(d, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0666) : -1;
        if (ok && fd < 0) { ok = px_errno(); }
        else if (ok) {
            size_t skip = len ? 2 : 0;
            ok = (!len || (write(fd, o.p, 2) == 2 && write(fd, app, len) == (ssize_t)len));
            for (size_t k = skip; ok && k < o.n; ) {
                ssize_t r = write(fd, o.p + k, o.n - k);
                if (r <= 0) ok = px_errno();
                else k += (size_t)r;
            }
            close(fd);
            if (!ok) unlink(d);
        }
        free(app);
    } else px_fail(PLAT_ERR_INVALID_DATA);
    free(o.p);
    free(px);
    free(file);
    free(s);
    free(d);
    return ok;
}

unsigned char *plat_image_pixels(const PlatChar *path, int *w, int *h) {
    char *p = px_u8(path);
    unsigned char *px = p ? lx_image_load(p, w, h) : NULL;
    free(p);
    if (px && (int64_t)*w * *h > 64000000) { free(px); px = NULL; }
    return px;
}

bool plat_image_crop(const PlatChar *src, const PlatChar *dst, int x, int y, int side, int out_side, int quality) {
    int w = 0, h = 0;
    unsigned char *px = plat_image_pixels(src, &w, &h), *part = NULL;
    char *d = px_u8(dst);
    Out o = { 0 };
    bool ok = false;
    if (px && d && side > 0 && x >= 0 && y >= 0 && x + side <= w && y + side <= h && (part = malloc((size_t)side * (size_t)side * 4)) != NULL) {
        for (int r = 0; r < side; r++) memcpy(part + (size_t)r * (size_t)side * 4, px + ((size_t)(y + r) * (size_t)w + (size_t)x) * 4, (size_t)side * 4);
        if (out_side != side) {
            unsigned char *z = lx_image_scale(part, side, side, out_side, out_side);
            free(part);
            part = z;
        }
        ok = part && stbi_write_jpg_to_func(put, &o, out_side, out_side, 4, part, quality) != 0 && !o.failed;
        int fd = ok ? open(d, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0666) : -1;
        ok = fd >= 0;
        for (size_t k = 0; ok && k < o.n;) {
            ssize_t r = write(fd, o.p + k, o.n - k);
            if (r > 0) k += (size_t)r;
            else ok = r < 0 && errno == EINTR;
        }
        if (fd >= 0 && close(fd)) ok = false;
        if (fd >= 0 && !ok) unlink(d);
    }
    free(o.p);
    free(part);
    free(px);
    free(d);
    return ok;
}
