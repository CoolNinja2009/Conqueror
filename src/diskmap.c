/* diskmap.c: the squarified treemap of Bruls, Huizing and van Wijk (2000). See diskmap.h. */
#include "diskmap.h"
#include <stdbool.h>

/* The worst aspect ratio of a row with the areas sum (total), largest max and smallest min, along a side. */
static double worst(double sum, double max, double min, double side) {
    if (sum <= 0 || min <= 0) return 1e30;
    double s2 = side * side, sum2 = sum * sum;
    double a = s2 * max / sum2, b = sum2 / (s2 * min);
    return a > b ? a : b;
}

void diskmap_layout(const uint64_t *sizes, int n, MapRect area, MapRect *out) {
    if (n <= 0) return;
    for (int i = 0; i < n; i++) out[i] = (MapRect){ area.x, area.y, 0, 0 };
    double total = 0;
    for (int i = 0; i < n; i++) total += (double)sizes[i];
    if (total <= 0 || area.w <= 0 || area.h <= 0) return;
    double scale = (double)area.w * (double)area.h / total;   /* area units per byte */
    double x = area.x, y = area.y, w = area.w, h = area.h;
    int i = 0;
    while (i < n && sizes[i] > 0) {
        double side = w < h ? w : h;   /* the row lies along the shorter side */
        int j = i;
        double sum = 0, max = 0, min = 0;
        double best = 1e30;
        while (j < n && sizes[j] > 0) {
            double a = (double)sizes[j] * scale;
            double nsum = sum + a, nmax = j == i ? a : max, nmin = a;   /* sorted: a is the smallest so far */
            double r = worst(nsum, nmax, nmin, side);
            if (j > i && r > best) break;
            best = r;
            sum = nsum;
            max = nmax;
            min = nmin;
            j++;
        }
        /* lay out items i..j-1 as one row */
        double thick = side > 0 ? sum / side : 0;
        double pos = 0;
        bool last = j >= n || sizes[j] == 0;
        for (int k = i; k < j; k++) {
            double len = thick > 0 ? (double)sizes[k] * scale / thick : 0;
            if (k == j - 1) len = side - pos;   /* no gap from rounding */
            if (w >= h) out[k] = (MapRect){ (float)x, (float)(y + pos), (float)(last ? w : thick), (float)len };
            else out[k] = (MapRect){ (float)(x + pos), (float)y, (float)len, (float)(last ? h : thick) };
            pos += len;
        }
        if (w >= h) { x += thick; w -= thick; }
        else { y += thick; h -= thick; }
        if (w < 0) w = 0;
        if (h < 0) h = 0;
        i = j;
    }
}
