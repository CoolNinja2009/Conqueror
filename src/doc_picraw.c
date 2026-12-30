/* doc_picraw.c: the saved pictures of old cameras that are not JPEG files (doc_pic.h): Sigma X3F, Kodak DCR and KDC. Also the
 * orientation of a Canon CRW. The files are not trusted: each size has a limit, and data that ends too soon gives zeros. */
#include "doc_pic.h"

#include <stdlib.h>
#include <string.h>

#define SIDE 8192                  /* the longest side of a saved picture */

static uint8_t clip8(int v) { return (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v); }

static uint8_t *canvas(int w, int h) {
    if (w < 16 || h < 16 || w > SIDE || h > SIDE) return NULL;
    uint8_t *px = malloc((size_t)w * h * 4);
    if (px) memset(px, 255, (size_t)w * h * 4);
    return px;
}

/* Rows of red, green and blue bytes. */
static uint8_t *plain_rows(PicSrc *s, uint64_t off, int w, int h, uint32_t row) {
    if (w > SIDE || h > SIDE || row < (uint32_t)w * 3 || off > s->size || (uint64_t)row * h > s->size - off) return NULL;
    uint8_t *px = canvas(w, h);
    for (int y = 0; px && y < h; y++)
        for (int x = 0; x < w; x++)
            for (int c = 0; c < 3; c++) px[((size_t)y * w + x) * 4 + c] = (uint8_t)pic_u8(s, off + (uint64_t)y * row + x * 3 + c);
    return px;
}

bool pic_rgb(PicSrc *s, const PicStrip *p, int turn, PicOut *o) {
    uint8_t *px = plain_rows(s, p->off, p->w, p->h, (uint32_t)p->w * 3);
    bool ok = px && pic_put_turned(o, px, p->w, p->h, turn);
    free(px);
    return ok;
}

/* ---- Sigma X3F ------------------------------------------------------------------------------------------------------- */

/* The differences between pixels as Huffman codes. The table has one word for each value: 5 bits with the length, then the code. The
 * last words of the block tell where each row starts. */
static uint8_t *packed_rows(PicSrc *s, uint64_t off, uint64_t end, int w, int h) {
    typedef struct Node { int16_t next[2], value; } Node;
    Node *t = calloc(256 * 26 + 1, sizeof *t);
    uint8_t *px = t ? canvas(w, h) : NULL;
    if (!px) { free(t); return NULL; }
    int nodes = 1;
    for (int i = 0; i < 256; i++) {
        uint32_t code = pic_u32(s, off + i * 4ull, false);
        int len = (int)(code >> 27), at = 0;
        if (len < 1 || len > 26) continue;
        for (int b = len - 1; b >= 0; b--) {
            int k = code >> b & 1;
            if (!t[at].next[k]) t[at].next[k] = (int16_t)nodes++;
            at = t[at].next[k];
        }
        t[at].value = (int16_t)i;
    }
    uint64_t rows = end - h * 4ull;
    bool ok = nodes > 1 && off + 256 * 4 + h * 4ull < end;
    for (int y = 0; ok && y < h; y++) {
        uint64_t p = off + 256 * 4 + pic_u32(s, rows + y * 4ull, false);
        uint8_t last[3] = { 0 };
        uint32_t bits = 0;
        int left = 0;
        for (int i = 0; ok && i < w * 3; i++) {
            int at = 0;
            while (t[at].next[0] || t[at].next[1]) {
                if (!left) {
                    if (p + 4 > rows) { ok = false; break; }
                    bits = pic_u32(s, p, true), p += 4, left = 32;
                }
                at = t[at].next[bits >> --left & 1];
                if (!at) { ok = false; break; }
            }
            last[i % 3] = (uint8_t)(last[i % 3] + t[at].value);
            px[((size_t)y * w + i / 3) * 4 + i % 3] = last[i % 3];
        }
    }
    free(t);
    if (!ok) { free(px); return NULL; }
    return px;
}

bool pic_x3f(PicSrc *s, PicOut *o) {
    if (s->size < 64 || pic_u32(s, 0, true) != 0x464F5662) return false;                 /* FOVb */
    uint64_t dir = pic_u32(s, s->size - 4, false);
    if (pic_u32(s, dir, true) != 0x53454364) return false;                               /* SECd */
    uint32_t n = pic_u32(s, dir + 8, false);
    uint64_t best = 0, best_end = 0;
    int bw = 0, bh = 0;
    for (uint32_t i = 0; i < n && i < 64; i++) {
        uint64_t e = dir + 12 + i * 12ull, off = pic_u32(s, e, false), len = pic_u32(s, e + 4, false);
        if (pic_u32(s, off, true) != 0x53454369 || pic_u32(s, off + 8, false) != 2) continue;   /* SECi, a picture to show */
        uint32_t form = pic_u32(s, off + 12, false), w = pic_u32(s, off + 16, false), h = pic_u32(s, off + 20, false);
        if ((form != 3 && form != 11) || w > SIDE || h > SIDE || (int)w <= bw) continue;
        best = off, best_end = off + len, bw = (int)w, bh = (int)h;
    }
    if (!best) return false;
    uint8_t *px = pic_u32(s, best + 12, false) == 3 ? plain_rows(s, best + 28, bw, bh, pic_u32(s, best + 24, false))
                                                    : packed_rows(s, best + 28, best_end < s->size ? best_end : s->size, bw, bh);
    bool ok = px && pic_put_rgba(o, px, bw, bh);
    free(px);
    return ok;
}

/* ---- Kodak DCR ------------------------------------------------------------------------------------------------------- */

/* One block of n values: first a length of 4 bits for each value, then the values. When a length is not possible, the block has plain
 * values of 12 bits. true: plain. */
static bool kodak_block(PicSrc *s, uint64_t *at, bool big, int *out, int n) {
    uint8_t len[400];
    uint64_t p = *at, bits = 0;
    int have = 0;
    n = (n + 3) & ~3;
    for (int i = 0; i < n; i += 2) {
        int c = pic_u8(s, p++);
        len[i] = c & 15, len[i + 1] = (uint8_t)(c >> 4);
        if (len[i] <= 12 && len[i + 1] <= 12) continue;
        p = *at;
        for (int k = 0; k < n; k += 8, p += 12) {
            uint32_t r[6];
            for (int j = 0; j < 6; j++) r[j] = pic_u16(s, p + j * 2ull, big), out[k + 2 + j] = (int)(r[j] & 0xFFF);
            for (int j = 0; j < 2; j++) out[k + j] = (int)(r[j] >> 12 << 8 | r[j + 2] >> 12 << 4 | r[j + 4] >> 12);
        }
        *at = p;
        return true;
    }
    if (n & 4) bits = (uint64_t)pic_u16(s, p, true), p += 2, have = 16;
    for (int i = 0; i < n; i++) {
        if (have < len[i]) {
            for (int j = 0; j < 32; j += 8) bits |= (uint64_t)pic_u8(s, p++) << (have + (j ^ 8));
            have += 32;
        }
        int v = (int)(bits & ((1u << len[i]) - 1));
        bits >>= len[i], have -= len[i];
        if (len[i] && !(v >> (len[i] - 1))) v -= (1 << len[i]) - 1;
        out[i] = v;
    }
    *at = p;
    return false;
}

/* Blocks of 128 x 2 pixels. Four pixels share their colour. The brightness has 10 bits. */
bool pic_kodak(PicSrc *s, const PicStrip *p, bool big, int turn, PicOut *o) {
    int w = p->w, h = p->h, v[400];
    uint8_t *px = canvas(w, h);
    uint64_t at = p->off;
    bool ok = px != NULL;
    for (int y = 0; ok && y < h; y += 2)
        for (int x = 0; ok && x < w; x += 128) {
            int n = w - x < 128 ? w - x : 128, light[2][2] = { { 0 } }, cb = 0, cr = 0;
            memset(v, 0, sizeof v);
            ok = at < s->size;
            kodak_block(s, &at, big, v, (n + 1) / 2 * 6);
            for (int i = 0; i < n; i += 2) {
                const int *b = v + i * 3;
                cb += b[4], cr += b[5];
                int g = -((cb + cr + 2) >> 2), add[3] = { g + cr, g, g + cb };
                for (int j = 0; j < 4; j++) {
                    int row = j >> 1, col = j & 1, *l = light[row];
                    l[col] = l[!col] + b[j];
                    if (y + row >= h || x + i + col >= w) continue;
                    uint8_t *d = px + ((size_t)(y + row) * w + x + i + col) * 4;
                    for (int c = 0; c < 3; c++) d[c] = clip8((l[col] + add[c]) >> 2);
                }
            }
        }
    ok = ok && pic_put_turned(o, px, w, h, turn);
    free(px);
    return ok;
}

/* ---- Canon CRW ------------------------------------------------------------------------------------------------------- */

/* A block of a CRW file has its list of records at the end. The record 0x1810 has the size and the angle of the picture. */
static int crw_block(PicSrc *s, uint64_t from, uint64_t end, bool big, int depth) {
    if (depth > 5 || end > s->size || end < from + 6) return 0;
    uint64_t list = from + pic_u32(s, end - 4, big);
    if (list + 2 > end) return 0;
    uint32_t n = pic_u16(s, list, big);
    for (uint32_t i = 0; i < n && i < 200; i++) {
        uint64_t e = list + 2 + i * 10ull;
        uint32_t tag = pic_u16(s, e, big), len = pic_u32(s, e + 2, big), off = pic_u32(s, e + 6, big);
        if (tag == 0x1810 && len >= 16) {
            int angle = ((int32_t)pic_u32(s, from + off + 12, big) % 360 + 360) % 360;
            return angle == 90 ? 6 : angle == 180 ? 3 : angle == 270 ? 8 : 1;
        }
        if (!(tag & 0xC000) && ((tag & 0x3800) == 0x2800 || (tag & 0x3800) == 0x3000)) {
            int turn = crw_block(s, from + off, from + off + len, big, depth + 1);
            if (turn) return turn;
        }
    }
    return 0;
}

int pic_crw_turn(PicSrc *s) {
    bool big = pic_u8(s, 0) == 'M';
    return crw_block(s, pic_u32(s, 2, big), s->size, big, 0);
}
