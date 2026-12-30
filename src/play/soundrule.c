/* soundrule.c: see soundrule.h. */
#include "soundrule.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "tagfind.h"

#define LEVEL (-18.0)
#define SILENT (-60.0)

const int eq_hz[EQ_BANDS] = { 31, 62, 125, 250, 500, 1000, 2000, 4000, 8000, 16000 };
const EqPreset eq_presets[] = {
    { "flat", "Flat", { 0 } },
    { "bass", "More bass", { 6, 5, 4, 2, 0, 0, 0, 0, 0, 0 } },
    { "less-bass", "Less bass", { -6, -5, -4, -2, 0, 0, 0, 0, 0, 0 } },
    { "treble", "More treble", { 0, 0, 0, 0, 0, 0, 1.5f, 3, 4.5f, 5.5f } },
    { "voice", "Voice", { -4, -3, -1.5f, 0, 1.5f, 3, 3.5f, 2.5f, 0.5f, -1 } },
    { "rock", "Rock", { 4, 3, 1.5f, 0, -1, -0.5f, 1, 2.5f, 3, 3 } },
    { "electronic", "Electronic", { 5, 4, 1.5f, 0, -1.5f, 0.5f, 0, 1, 3, 4 } },
    { "acoustic", "Acoustic", { 2, 2, 1.5f, 0.5f, 1, 0.5f, 1.5f, 2, 1.5f, 1 } },
    { "classical", "Classical", { 2.5f, 2, 1, 0, 0, 0, -0.5f, 0, 1.5f, 2.5f } },
    { "small", "Small speakers", { -6, 2, 4, 3, 1, 0, 1, 2, 2.5f, 1.5f } },
};
const int eq_preset_count = (int)(sizeof eq_presets / sizeof *eq_presets);

bool eq_flat(const float g[EQ_BANDS]) {
    for (int i = 0; i < EQ_BANDS; i++) if (fabsf(g[i]) > 0.04f) return false;
    return true;
}

float eq_pregain(const float g[EQ_BANDS]) {
    float top = 0;
    for (int i = 0; i < EQ_BANDS; i++) if (g[i] > top) top = g[i];
    return -top;
}

void eq_filter(const float g[EQ_BANDS], char *out, size_t cap) {
    int n = snprintf(out, cap, "lavfi=[volume@pre=volume=%.1fdB", (double)eq_pregain(g));
    for (int i = 0; i < EQ_BANDS && n > 0 && (size_t)n < cap; i++)
        n += snprintf(out + n, cap - (size_t)n, ",equalizer@b%d=f=%d:t=o:w=1:g=%.1f", i, eq_hz[i], (double)g[i]);
    if (n > 0 && (size_t)n < cap) snprintf(out + n, cap - (size_t)n, "]");
}

int eq_find(const float g[EQ_BANDS]) {
    for (int p = 0; p < eq_preset_count; p++) {
        int i = 0;
        while (i < EQ_BANDS && fabsf(g[i] - eq_presets[p].gain[i]) < 0.06f) i++;
        if (i == EQ_BANDS) return p;
    }
    return -1;
}

void eq_text(const float g[EQ_BANDS], char *out, size_t cap) {
    int n = 0;
    out[0] = 0;
    for (int i = 0; i < EQ_BANDS && (size_t)n < cap; i++) n += snprintf(out + n, cap - (size_t)n, i ? " %.1f" : "%.1f", (double)g[i]);
}

bool eq_read(const char *s, float g[EQ_BANDS]) {
    float v[EQ_BANDS];
    for (int i = 0; i < EQ_BANDS; i++) {
        char *end;
        double d = strtod(s, &end);
        if (end == s || !isfinite(d)) return false;
        v[i] = (float)fmax(-EQ_MAX, fmin(EQ_MAX, d));
        s = end;
    }
    memcpy(g, v, sizeof v);
    return true;
}

static bool number_after(const char *text, const char *name, const char *unit, double *v) {
    const char *at = NULL;
    for (const char *p = text; (p = strstr(p, name)) != NULL; p += strlen(name)) at = p + strlen(name);   /* the last one: the summary */
    if (!at) return false;
    char *end;
    *v = strtod(at, &end);
    while (*end == ' ') end++;
    return end != at && !strncmp(end, unit, strlen(unit)) && isfinite(*v);
}

bool loud_read(const char *report, double *lufs, double *peak) {
    const char *sum = strstr(report, "Summary:");
    if (!sum || !number_after(sum, " I:", "LUFS", lufs) || *lufs < SILENT) return false;
    if (!number_after(sum, "Peak:", "dBFS", peak)) *peak = 0;
    return true;
}

double loud_gain(double lufs, double peak) {
    double g = fmin(LEVEL - lufs, -1 - peak);
    return fmax(-24, fmin(12, g));
}

double fade_seconds(double wanted, const FadeSong *out, const FadeSong *in) {
    if (wanted < 0.5 || out->length < 30 || in->length < 30) return 0;
    const char *a = out->album_artist[0] ? out->album_artist : out->artist, *b = in->album_artist[0] ? in->album_artist : in->artist;
    if (out->album[0] && tagfind_same(out->album, in->album) && tagfind_same(a, b) && out->track > 0 &&
        ((in->disc == out->disc && in->track == out->track + 1) || (in->disc == out->disc + 1 && in->track == 1))) return 0;
    return fmin(wanted, fmin(out->length, in->length) / 4);
}

void fade_gains(double part, double *out_db, double *in_db) {
    part = fmax(0, fmin(1, part));
    *out_db = fmax(-90, 20 * log10(fmax(1e-6, cos(part * 1.5707963267948966))));
    *in_db = fmax(-90, 20 * log10(fmax(1e-6, sin(part * 1.5707963267948966))));
}

double sleep_gain(double left, double fade) {
    if (left >= fade || fade <= 0) return 0;
    return left <= 0 ? -60 : 40 * log10(fmax(0.0316, left / fade));   /* the ear hears an even way down */
}
