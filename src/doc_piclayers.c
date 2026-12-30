/* doc_piclayers.c: pictures of files with layers (doc_pic.h): Photoshop (the flat picture that it saves with the layers, PSD and PSB),
 * GIMP (XCF) and Aseprite, whose layers are put together here in the normal blend mode. */
#include "doc_pic.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "miniz.h"

#define MOST_PIXELS (120ll << 20)

static uint8_t clamp8(double v) { return v <= 0 ? 0 : v >= 255 ? 255 : (uint8_t)(v + 0.5); }

/* One big-endian sample as a byte. A float is linear light, but the transparency and a mask are values as they are (flat). */
static uint8_t sample_as(const uint8_t *p, int bytes, bool real, bool flat) {
    if (bytes == 1 || !real) return p[0];
    if (bytes == 4) {
        uint32_t u = (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
        float f;
        memcpy(&f, &u, 4);
        return f > 0 ? clamp8((flat ? f : pow(f, 1 / 2.2)) * 255) : 0;
    }
    if (bytes == 2) {                                /* half */
        int e = p[0] >> 2 & 31, m = (p[0] & 3) << 8 | p[1];
        double f = p[0] & 0x80 || (!e && !m) ? 0 : e ? ldexp(1 + m / 1024.0, e - 15) : ldexp(m / 1024.0, -14);
        return clamp8((flat ? f : pow(f, 1 / 2.2)) * 255);
    }
    return p[0];
}

static uint8_t sample(const uint8_t *p, int bytes, bool real) { return sample_as(p, bytes, real, false); }

/* ---- Photoshop ------------------------------------------------------------------------------------------------------- */

static bool photoshop(PicSrc *s, PicOut *o) {
    bool big = pic_u16(s, 4, true) == 2, clear = false, ok = false;
    int chans = (int)pic_u16(s, 12, true), depth = (int)pic_u16(s, 22, true), mode = (int)pic_u16(s, 24, true);
    int64_t h = pic_u32(s, 14, true), w = pic_u32(s, 18, true);
    if (pic_u32(s, 0, true) != 0x38425053 || w < 1 || h < 1 || w > 300000 || h > 300000 || chans < 1 || chans > 56) return false;
    if (depth != 1 && depth != 8 && depth != 16 && depth != 32) return false;
    if (mode == 2 && depth != 8) return false;       /* numbers of colours are bytes */
    uint64_t p = 26;
    uint8_t colours[768] = { 0 };
    uint32_t n = pic_u32(s, p, true);
    if (mode == 2 && n == 768) pic_read(s, p + 4, colours, 768);
    p += 4 + (uint64_t)n;                            /* colours */
    p += 4 + (uint64_t)pic_u32(s, p, true);          /* resources */
    uint64_t len = big ? (uint64_t)pic_u32(s, p, true) << 32 | pic_u32(s, p + 4, true) : pic_u32(s, p, true);
    if (len) clear = (int16_t)pic_u16(s, p + (big ? 16 : 8), true) < 0;   /* a negative count of layers: a channel has the transparency */
    p += (big ? 8 : 4) + len;
    uint32_t packed = pic_u16(s, p, true);
    p += 2;
    if (packed > 1 || p >= s->size) return false;
    int colour = mode == 3 || mode == 9 ? 3 : mode == 4 ? 4 : 1, use = colour + (clear && chans > colour && (mode == 3 || mode == 1) ? 1 : 0);
    if (chans < colour) return false;
    int64_t longest = w > h ? w : h, step = (longest + PIC_EDGE - 1) / PIC_EDGE;
    int ow = (int)(w / step), oh = (int)(h / step), bytes = depth == 1 ? 1 : depth / 8;
    if (ow < 1) ow = 1;
    if (oh < 1) oh = 1;
    if (step > w || step > h) return false;
    size_t row = depth == 1 ? (size_t)(w + 7) / 8 : (size_t)w * bytes;
    uint8_t *plane[5] = { 0 }, *line = calloc(1, row), *in = malloc(row * 2 + 1024), *counts = NULL;
    uint32_t *sum = malloc(sizeof *sum * (size_t)ow);
    uint64_t at = p;
    if (packed) {
        uint64_t table = (uint64_t)h * chans * (big ? 4 : 2);
        counts = pic_load(s, p, table);
        at = p + table;
    }
    ok = line && in && sum && (!packed || counts);
    for (int c = 0; ok && c < use; c++) {
        ok = (plane[c] = calloc((size_t)ow, (size_t)oh)) != NULL;
        for (int64_t y = 0; ok && y < h; y++) {
            size_t size = row;
            if (packed) {
                const uint8_t *q = counts + ((uint64_t)c * h + y) * (big ? 4 : 2);
                size = big ? (size_t)q[0] << 24 | (size_t)q[1] << 16 | (size_t)q[2] << 8 | q[3] : (size_t)q[0] << 8 | q[1];
            }
            int64_t oy = y / step;
            if (oy < oh) {
                if (size > row * 2 + 1024 || !pic_read(s, at, packed ? in : line, size)) break;   /* cut off: show what is there */
                if (packed)
                    for (size_t i = 0, d = 0; i < size && d < row;) {
                        int v = (int8_t)in[i++];
                        if (v == -128) continue;
                        size_t run = (size_t)(v < 0 ? 1 - v : v + 1);
                        if (run > row - d) run = row - d;
                        if (v < 0) { if (i < size) memset(line + d, in[i], run); i++; }
                        else { if (run > size - i) run = size - i; memcpy(line + d, in + i, run); i += (size_t)v + 1; }
                        d += run;
                    }
                if (y % step == 0) memset(sum, 0, sizeof *sum * (size_t)ow);
                if (mode == 2) {                     /* numbers of colours have no average */
                    if (y % step == 0) for (int x = 0; x < ow; x++) sum[x] = line[x * step] * (uint32_t)(step * step);
                } else
                    for (int x = 0; x < ow; x++)
                        for (int64_t k = 0; k < step; k++) {
                            int64_t xx = x * step + k;
                            sum[x] += depth == 1 ? (line[xx / 8] >> (7 - xx % 8) & 1 ? 0u : 255u) : sample(line + xx * bytes, bytes, depth == 32);
                        }
                if (y % step == step - 1) for (int x = 0; x < ow; x++) plane[c][(size_t)oy * ow + x] = (uint8_t)(sum[x] / (uint32_t)(step * step));
            }
            at += size;
        }
    }
    uint8_t *px = ok ? malloc((size_t)ow * oh * 4) : NULL;
    for (size_t i = 0; px && i < (size_t)ow * oh; i++) {
        uint8_t *d = px + i * 4;
        d[3] = 255;
        if (mode == 2) { int v = plane[0][i]; d[0] = colours[v], d[1] = colours[256 + v], d[2] = colours[512 + v]; }
        else if (mode == 4) for (int c = 0; c < 3; c++) d[c] = (uint8_t)(plane[c][i] * plane[3][i] / 255);
        else if (mode == 9) {
            double fy = (plane[0][i] / 2.55 + 16) / 116, f[3] = { fy + (plane[1][i] - 128) / 500.0, fy, fy - (plane[2][i] - 128) / 200.0 };
            for (int k = 0; k < 3; k++) f[k] = f[k] > 0.20689 ? f[k] * f[k] * f[k] : (f[k] - 16 / 116.0) / 7.787;
            double X = f[0] * 0.9642, Y = f[1], Z = f[2] * 0.8249;
            double l[3] = { 3.1339 * X - 1.6169 * Y - 0.4906 * Z, -0.9788 * X + 1.9161 * Y + 0.0335 * Z, 0.0719 * X - 0.2290 * Y + 1.4052 * Z };
            for (int k = 0; k < 3; k++) d[k] = l[k] <= 0 ? 0 : clamp8((l[k] <= 0.0031308 ? 12.92 * l[k] : 1.055 * pow(l[k], 1 / 2.4) - 0.055) * 255);
        } else for (int c = 0; c < 3; c++) d[c] = plane[colour == 3 ? c : 0][i];
        if (use > colour) {                          /* the colours are already on white */
            int a = plane[colour][i];
            for (int c = 0; c < 3; c++) d[c] = a ? clamp8((d[c] - (255.0 - a)) * 255 / a) : 0;
            d[3] = (uint8_t)a;
        }
    }
    ok = px && pic_put_rgba(o, px, ow, oh);
    for (int c = 0; c < 5; c++) free(plane[c]);
    free(px), free(line), free(in), free(counts), free(sum);
    return ok;
}

/* ---- layers together -------------------------------------------------------------------------------------------------- */

static void over(uint8_t *d, const uint8_t *c, int a) {
    if (a <= 0) return;
    int under = d[3] * (255 - a) / 255, all = a + under;
    for (int k = 0; k < 3; k++) d[k] = (uint8_t)((c[k] * a + d[k] * under) / all);
    d[3] = (uint8_t)all;
}

/* ---- GIMP ------------------------------------------------------------------------------------------------------------- */

typedef struct Xcf { PicSrc *s; bool wide, real, flat; int bytes, packed; } Xcf;   /* flat: the colours are not linear light */

static uint64_t pointer(const Xcf *x, uint64_t *p) {
    uint64_t v = pic_u32(x->s, *p, true);
    *p += 4;
    if (x->wide) v = v << 32 | pic_u32(x->s, *p, true), *p += 4;
    return v;
}

/* The pixels of a layer or a mask, with chans bytes for each pixel (free). */
static uint8_t *tiles(const Xcf *x, uint64_t p, int w, int h, bool is_mask, int *chans) {
    PicSrc *s = x->s;
    int bpp = (int)pic_u32(s, p + 8, true);
    if ((int)pic_u32(s, p, true) != w || (int)pic_u32(s, p + 4, true) != h || bpp < 1 || bpp > 32 || bpp % x->bytes) return NULL;
    int n = *chans = bpp / x->bytes;
    if (n > 4) return NULL;
    p += 12;
    uint64_t level = pointer(x, &p) + 8, room = 64 * 64 * (uint64_t)bpp;
    uint8_t *out = calloc((size_t)w * h, (size_t)n), *in = malloc((size_t)room * 2), *px = malloc((size_t)room);
    for (int y = 0; out && in && px && y < h; y += 64)
        for (int xx = 0; xx < w; xx += 64) {
            uint64_t at = pointer(x, &level);
            int tw = w - xx < 64 ? w - xx : 64, th = h - y < 64 ? h - y : 64;
            size_t count = (size_t)tw * th, all = count * bpp, have = (size_t)room * 2;
            if (!at || at >= s->size) goto done;
            if (have > s->size - at) have = (size_t)(s->size - at);
            if (!pic_read(s, at, in, have)) goto done;
            memset(px, 0, all);
            if (x->packed == 0) memcpy(px, in, have < all ? have : all);
            else if (x->packed == 2) tinfl_decompress_mem_to_mem(px, all, in, have, TINFL_FLAG_PARSE_ZLIB_HEADER);
            else {
                size_t i = 0;
                for (int b = 0; b < bpp; b++)
                    for (size_t d = 0; d < count && i + 1 < have;) {
                        int op = in[i++];
                        size_t run = op < 128 ? (size_t)op + 1 : (size_t)256 - op;
                        if ((op == 127 || op == 128) && i + 2 < have) run = (size_t)in[i] << 8 | in[i + 1], i += 2;
                        for (size_t k = 0; k < run && d < count && i < have; k++, d++) {
                            px[d * bpp + b] = in[i];
                            if (op >= 128) i++;
                        }
                        if (op < 128) i++;
                    }
            }
            for (int ty = 0; ty < th; ty++)
                for (int tx = 0; tx < tw; tx++)
                    for (int c = 0; c < n; c++)
                        out[((size_t)(y + ty) * w + xx + tx) * n + c] = sample_as(px + ((size_t)ty * tw + tx) * bpp + c * x->bytes, x->bytes, x->real, x->flat || is_mask || (c == n - 1 && n % 2 == 0));
        }
done:
    free(in), free(px);
    return out;
}

static bool gimp(PicSrc *s, PicOut *o) {
    char head[14] = "";
    if (!pic_read(s, 0, head, 14) || memcmp(head, "gimp xcf ", 9)) return false;
    int version = head[9] == 'v' ? atoi(head + 10) : 0;
    int w = (int)pic_u32(s, 14, true), h = (int)pic_u32(s, 18, true), base = (int)pic_u32(s, 22, true);
    if (w < 1 || h < 1 || (int64_t)w * h > MOST_PIXELS) return false;
    Xcf x = { s, version >= 11, false, false, 1, 1 };
    uint64_t p = 26;
    if (version >= 4) {
        int precision = (int)pic_u32(s, p, true);
        p += 4;
        if (version >= 7) {
            x.bytes = precision < 200 ? 1 : precision < 300 || (precision >= 500 && precision < 600) ? 2 : precision < 700 ? 4 : 8;
            x.real = precision >= 500;
            x.flat = precision % 100 != 0;
        }
    }
    uint8_t colours[768] = { 0 };
    for (int i = 0; i < 1000; i++) {
        uint32_t id = pic_u32(s, p, true), n = pic_u32(s, p + 4, true);
        if (id == 17) x.packed = pic_u8(s, p + 8);
        if (id == 1) { uint32_t k = pic_u32(s, p + 8, true); pic_read(s, p + 12, colours, k > 256 ? 768 : k * 3); }
        p += 8 + (uint64_t)n;
        if (!id || p > s->size) break;
    }
    if (x.bytes > 4 || x.packed > 2) return false;
    uint64_t *layer = calloc(4096, sizeof *layer);
    uint8_t *all = calloc((size_t)w * h, 4);
    int n = 0;
    while (layer && n < 4096 && (layer[n] = pointer(&x, &p)) != 0) n++;
    bool up[64] = { false };                         /* the groups around a layer that show. The file has a group before its layers */
    for (int i = 0; layer && i < n; i++) {
        uint64_t q = layer[i] + 12;
        bool shown = true, group = false;
        uint32_t depth = 0;
        q += 4 + (uint64_t)pic_u32(s, q, true);
        for (int k = 0; k < 1000; k++) {
            uint32_t id = pic_u32(s, q, true), len = pic_u32(s, q + 4, true);
            if (id == 8) shown = pic_u32(s, q + 8, true) != 0;
            else if (id == 29) group = true;
            else if (id == 30) depth = len / 4 ? len / 4 - 1 : 0;   /* its path of places from the top */
            q += 8 + (uint64_t)len;
            if (!id || q > s->size) break;
        }
        if (depth >= 64) continue;
        shown = shown && (!depth || up[depth - 1]);
        if (group) up[depth] = shown;
        else if (!shown) layer[i] = 0;
    }
    for (int i = n - 1; all && i >= 0; i--) {        /* from the lowest layer */
        if (!layer[i]) continue;
        uint64_t q = layer[i];
        int lw = (int)pic_u32(s, q, true), lh = (int)pic_u32(s, q + 4, true), ox = 0, oy = 0, chans = 0, mc = 0;
        double opacity = 1;
        bool shown = true, group = false, masked = false;
        q += 12;
        q += 4 + (uint64_t)pic_u32(s, q, true);
        for (int k = 0; k < 1000; k++) {
            uint32_t id = pic_u32(s, q, true), len = pic_u32(s, q + 4, true), v = pic_u32(s, q + 8, true);
            if (id == 6) opacity = v / 255.0;
            else if (id == 8) shown = v != 0;
            else if (id == 11) masked = v != 0;
            else if (id == 15) ox = (int)v, oy = (int)pic_u32(s, q + 12, true);
            else if (id == 29) group = true;
            q += 8 + (uint64_t)len;
            if (!id || q > s->size) break;
        }
        if (!shown || group || lw < 1 || lh < 1 || (int64_t)lw * lh > MOST_PIXELS) continue;
        uint64_t hier = pointer(&x, &q), mask = pointer(&x, &q);
        uint8_t *px = tiles(&x, hier, lw, lh, false, &chans), *m = NULL;
        if (px && mask && masked) {
            mask += 8, mask += 4 + (uint64_t)pic_u32(s, mask, true);
            for (int k = 0; k < 100; k++) {
                uint32_t id = pic_u32(s, mask, true);
                mask += 8 + (uint64_t)pic_u32(s, mask + 4, true);
                if (!id) break;
            }
            m = tiles(&x, pointer(&x, &mask), lw, lh, true, &mc);
        }
        for (int y = 0; px && y < lh; y++)
            for (int xx = 0; xx < lw; xx++) {
                int64_t dx = (int64_t)xx + ox, dy = (int64_t)y + oy;
                if (dx < 0 || dy < 0 || dx >= w || dy >= h) continue;
                size_t at = (size_t)y * lw + xx;
                const uint8_t *c = px + at * chans;
                uint8_t rgb[3];
                if (base == 2) memcpy(rgb, colours + c[0] * 3, 3);
                else for (int k = 0; k < 3; k++) rgb[k] = c[chans >= 3 ? k : 0];
                int a = chans == 2 || chans == 4 ? c[chans - 1] : 255;
                if (m && mc == 1) a = a * m[at] / 255;
                over(all + ((size_t)dy * w + (size_t)dx) * 4, rgb, (int)(a * opacity + 0.5));
            }
        free(px), free(m);
    }
    bool ok = all && n && pic_put_rgba(o, all, w, h);
    free(all), free(layer);
    return ok;
}

/* ---- Aseprite: the first frame ------------------------------------------------------------------------------------------ */

static bool aseprite(PicSrc *s, PicOut *o) {
    int w = (int)pic_u16(s, 8, false), h = (int)pic_u16(s, 10, false), bits = (int)pic_u16(s, 12, false), none = pic_u8(s, 28);
    if (pic_u16(s, 4, false) != 0xA5E0 || w < 1 || h < 1 || (int64_t)w * h > MOST_PIXELS || (bits != 8 && bits != 16 && bits != 32)) return false;
    bool faded = pic_u32(s, 14, false) & 1;
    uint8_t colours[256][4] = { { 0 } }, *all = calloc((size_t)w * h, 4);
    struct { bool shown, back; int opacity; } layer[1024];
    bool parent[64] = { false };
    int layers = 0;
    uint32_t old = pic_u16(s, 128 + 6, false), chunks = pic_u32(s, 128 + 12, false);
    if (!chunks) chunks = old;
    uint64_t p = 128 + 16;
    for (uint32_t i = 0; all && i < chunks && i < 100000 && p + 6 < s->size; i++) {
        uint32_t len = pic_u32(s, p, false), type = pic_u16(s, p + 4, false);
        uint64_t q = p + 6;
        if (len < 6) break;
        if (type == 0x2004 && layers < 1024) {
            uint32_t flags = pic_u16(s, q, false), kind = pic_u16(s, q + 2, false), level = pic_u16(s, q + 4, false);
            bool shown = (flags & 1) && (!level || level > 63 || parent[level - 1]);
            if (level < 64) parent[level] = shown;
            layer[layers].shown = shown && kind != 1;
            layer[layers].back = (flags & 8) != 0;
            layer[layers++].opacity = faded ? pic_u8(s, q + 12) : 255;
        } else if (type == 0x2019) {
            uint32_t first = pic_u32(s, q + 4, false), last = pic_u32(s, q + 8, false);
            uint64_t e = q + 20;
            for (uint32_t k = first; k <= last && k < 256; k++) {
                bool named = pic_u16(s, e, false) & 1;
                pic_read(s, e + 2, colours[k], 4);
                e += 6;
                if (named) e += 2 + (uint64_t)pic_u16(s, e, false);
            }
        } else if (type == 0x0004) {
            uint32_t packets = pic_u16(s, q, false), at = 0;
            uint64_t e = q + 2;
            for (uint32_t k = 0; k < packets && k < 256; k++) {
                at += (uint32_t)pic_u8(s, e);
                uint32_t n = (uint32_t)pic_u8(s, e + 1);
                e += 2;
                for (uint32_t j = 0; j < (n ? n : 256); j++, at++, e += 3)
                    if (at < 256) pic_read(s, e, colours[at], 3), colours[at][3] = 255;
            }
        } else if (type == 0x2005) {
            int l = (int)pic_u16(s, q, false), x = (int16_t)pic_u16(s, q + 2, false), y = (int16_t)pic_u16(s, q + 4, false);
            int opacity = pic_u8(s, q + 6), kind = (int)pic_u16(s, q + 7, false), cw = (int)pic_u16(s, q + 16, false), ch = (int)pic_u16(s, q + 18, false);
            size_t n = (size_t)cw * ch * bits / 8, have = len > 26 ? len - 26 : 0;
            uint8_t *in = l < layers && layer[l].shown && n && have && (kind == 0 || kind == 2) ? pic_load(s, q + 20, have) : NULL, *px = in ? calloc(1, n) : NULL;
            if (px && kind == 0) memcpy(px, in, n < have ? n : have);
            else if (px) tinfl_decompress_mem_to_mem(px, n, in, have, TINFL_FLAG_PARSE_ZLIB_HEADER);
            for (int yy = 0; px && yy < ch; yy++)
                for (int xx = 0; xx < cw; xx++) {
                    if (x + xx < 0 || y + yy < 0 || x + xx >= w || y + yy >= h) continue;
                    const uint8_t *c = px + ((size_t)yy * cw + xx) * bits / 8;
                    uint8_t v[4];
                    if (bits == 32) memcpy(v, c, 4);
                    else if (bits == 16) v[0] = v[1] = v[2] = c[0], v[3] = c[1];
                    else { memcpy(v, colours[c[0]], 4); if (c[0] == none && !layer[l].back) v[3] = 0; }
                    over(all + ((size_t)(y + yy) * w + x + xx) * 4, v, v[3] * opacity / 255 * layer[l].opacity / 255);
                }
            free(in), free(px);
        }
        p += len;
    }
    /* pixel art is small: whole steps keep its pixels sharp */
    int grow = 640 / (w > h ? w : h);
    bool ok = false;
    if (all && grow > 1) {
        uint8_t *big = malloc((size_t)w * grow * h * grow * 4);
        for (int y = 0; big && y < h * grow; y++)
            for (int x = 0; x < w * grow; x++) memcpy(big + ((size_t)y * w * grow + x) * 4, all + ((size_t)(y / grow) * w + x / grow) * 4, 4);
        ok = big && pic_put_rgba(o, big, w * grow, h * grow);
        free(big);
    } else ok = all && pic_put_rgba(o, all, w, h);
    free(all);
    return ok;
}

bool pic_layers(PicSrc *s, const char *ext, PicOut *o) {
    if (!strncmp(ext, "ps", 2)) return photoshop(s, o);
    return !strcmp(ext, "xcf") ? gimp(s, o) : aseprite(s, o);
}
