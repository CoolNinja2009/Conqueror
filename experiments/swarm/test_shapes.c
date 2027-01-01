/* test_shapes.c: each shape has points that are finite, in the space and in time. With `sheet <folder>` it also draws all shapes for a person to look at. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "plat_time.h"
#include "shapes.h"

static int checks, failed;
static double seconds(void) { return (double)plat_perf_counter() / (double)plat_perf_frequency(); }
static void check(bool ok, const char *what, const char *name) { checks++; if (!ok) failed++, printf("FAILED: %s: %s\n", name, what); }

enum { W = 260, COLS = 6, ROWS = 5 };
static float glow[ROWS * W][COLS * W][3];

static void draw(const Cloud *c, int cell) {
    int ox = cell % COLS * W, oy = cell / COLS * W;
    float yaw = c->flat ? 0.35f : 0.7f, pitch = c->pitch, cy = cosf(yaw), sy = sinf(yaw), cp = cosf(pitch), sp = sinf(pitch);
    for (int i = 0; i < c->n; i++) {
        ShapePoint p = c->p[i];
        float x = p.x * cy - p.z * sy, z = p.x * sy + p.z * cy, y = p.y * cp - z * sp;
        z = p.y * sp + z * cp;
        float d = c->far - z, s = W * 0.92f / d;
        int px = ox + W / 2 + (int)floorf(x * s), py = oy + W / 2 - (int)floorf(y * s);
        if (px < ox || px >= ox + W || py < oy || py >= oy + W) continue;
        float n = c->style.four > 0 ? 1 : 0.35f + 0.65f * fmaxf(0, p.nx * -0.3f + p.ny * 0.6f + p.nz * 0.7f), b = n * 16 / (d * d) / 5;
        glow[py][px][0] += b * (0.4f + 0.9f * p.ear), glow[py][px][1] += b * 0.75f, glow[py][px][2] += b * (1.3f - 0.9f * p.ear);
    }
}
static void save(const char *folder, int sheet) {
    char path[600];
    snprintf(path, sizeof path, "%s/sheet%02d.ppm", folder, sheet);
    FILE *f = fopen(path, "wb");
    if (!f) return;
    fprintf(f, "P6\n%d %d\n255\n", COLS * W, ROWS * W);
    for (int y = 0; y < ROWS * W; y++) for (int x = 0; x < COLS * W; x++) for (int c = 0; c < 3; c++) fputc((int)(255 * powf(1 - expf(-glow[y][x][c] * 0.55f), 0.6f)), f);
    fclose(f);
    memset(glow, 0, sizeof glow);
}

int main(int n, char **a) {
    const char *folder = n > 2 && !strcmp(a[1], "sheet") ? a[2] : NULL;
    int only = n > 3 ? atoi(a[3]) : -1, all = shapes_count(), shown = 0;
    double longest = 0, sum = 0;
    for (int i = 0; i < all; i++) {
        if (only >= 0 && i / (COLS * ROWS) != only) continue;
        Cloud c;
        double t = seconds();
        bool ok = shapes_make(i, &c);
        t = seconds() - t, sum += t;
        if (t > longest) longest = t;
        check(ok, "no points", shapes_name(i));
        if (!ok) { shown++; continue; }
        int bad = 0;
        double r = 0;
        for (int j = 0; j < c.n; j++) {
            const float *p = &c.p[j].x;
            for (int q = 0; q < 8; q++) if (!isfinite(p[q])) { bad++; break; }
            r += sqrtf(p[0] * p[0] + p[1] * p[1] + p[2] * p[2]);
        }
        check(!bad, "points that are not numbers", shapes_name(i)), check(c.n >= 20000, "too few points", shapes_name(i));
        check(r / c.n > 0.35 && r / c.n < 2.4, "a wrong size", shapes_name(i)), check(t < 4, "too slow", shapes_name(i));
        for (int j = 0; j < i; j++) if (!strcmp(shapes_name(i), shapes_name(j))) check(false, "two shapes with this name", shapes_name(i));
        if (t > 1) printf("%5.2f s  %s\n", t, shapes_name(i));
        if (folder) { draw(&c, shown % (COLS * ROWS)); printf("%d.%d %s (%d points)\n", i / (COLS * ROWS), i % (COLS * ROWS), shapes_name(i), c.n); }
        shapes_free(&c), shown++;
        if (folder && (shown % (COLS * ROWS) == 0 || i == all - 1)) save(folder, i / (COLS * ROWS));
    }
    printf("%d shapes, the longest %.2f s, %.2f s on average. %d checks, %d failed\n", all, longest, sum / all, checks, failed);
    return failed != 0;
}
