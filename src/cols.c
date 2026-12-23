/* cols.c: the saved forms of the Details columns (see cols.h). */
#include "cols.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const int movable[COLS_MOVABLE] = { COL_MODIFIED, COL_TYPE, COL_SIZE, COL_LENGTH, COL_RATING, COL_DIMS, COL_TAKEN };

bool cols_movable(int c) {
    for (int i = 0; i < COLS_MOVABLE; i++)
        if (movable[i] == c) return true;
    return false;
}

void cols_order_read(int64_t saved, int seq[COLS_MOVABLE]) {
    int digit[COLS_MOVABLE], n = 0;
    uint32_t seen = 0;
    for (; saved > 0; saved /= 10) {
        int c = (int)(saved % 10);
        if (n == COLS_MOVABLE || !cols_movable(c) || (seen & (1u << c))) { n = 0; seen = 0; break; }
        digit[n++] = c;
        seen |= 1u << c;
    }
    int k = 0;
    while (n > 0) seq[k++] = digit[--n];
    for (int i = 0; i < COLS_MOVABLE; i++)
        if (!(seen & (1u << movable[i]))) seq[k++] = movable[i];
}

int64_t cols_order_write(const int seq[COLS_MOVABLE]) {
    int64_t v = 0;
    for (int i = 0; i < COLS_MOVABLE; i++) v = v * 10 + seq[i];
    return v;
}

bool cols_order_move(int seq[COLS_MOVABLE], int c, int k) {
    int from = -1;
    for (int i = 0; i < COLS_MOVABLE; i++)
        if (seq[i] == c) from = i;
    if (from < 0 || k < 0) return false;
    if (k > from) k--;   /* the place counts the column itself */
    if (k > COLS_MOVABLE - 1) k = COLS_MOVABLE - 1;
    if (k == from) return false;
    if (k > from) memmove(seq + from, seq + from + 1, sizeof *seq * (size_t)(k - from));
    else memmove(seq + k + 1, seq + k, sizeof *seq * (size_t)(from - k));
    seq[k] = c;
    return true;
}

uint32_t cols_hidden_read(int64_t hidden, int64_t extra) {
    return ((uint32_t)hidden & ~COLS_EXTRA) | (~(uint32_t)extra & COLS_EXTRA);
}

int64_t cols_hidden_write(uint32_t hidden) { return hidden & ~COLS_EXTRA; }
int64_t cols_extra_write(uint32_t hidden) { return ~hidden & COLS_EXTRA; }

void cols_widths_write(char *out, size_t cap, const float *w, int n) {
    size_t k = 0;
    if (cap) out[0] = 0;
    for (int i = 0; i < n && k < cap; i++) k += (size_t)snprintf(out + k, cap - k, "%s%.0f", i ? "," : "", (double)w[i]);
}

int cols_widths_read(const char *s, float *w, int n) {
    int k = 0;
    if (s && *s == '[') s++;
    while (s && k < n) {
        char *end;
        double v = strtod(s, &end);
        if (end == s) break;
        w[k++] = (float)v;
        if (*end != ',') break;
        s = end + 1;
    }
    return k;
}
