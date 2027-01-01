/* settings.c: see settings.h. */
#include "settings.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

const SettingInfo SETTING[SETTING_COUNT] = {
#define X(name, group, label, lo, hi, start, kind, help) { #name, label, help, lo, hi, start, kind, group },
    SETTINGS(X)
#undef X
};
const char *const SETTING_GROUP_NAMES[SETTING_GROUPS] = { "Explosions", "Before a drop", "Shapes", "Sound", "Movement", "Camera", "Light", "Colors", "My colors", "Program" };

float *setting_at(Settings *s, int i) { return (float *)(void *)((char *)s + (size_t)i * sizeof(float)); }
static float value_at(const Settings *s, int i) { float v; memcpy(&v, (const char *)s + (size_t)i * sizeof v, sizeof v); return v; }

void settings_start(Settings *s) { for (int i = 0; i < SETTING_COUNT; i++) *setting_at(s, i) = SETTING[i].start; }

void settings_mode(Settings *s, SettingMode mode) {
    Settings t;
    settings_start(&t);
    if (mode == MODE_MILD) t.explode_on = 2, t.explode_gap = 3.6f, t.drop_rest = 3.6f, t.explode_small = 0.48f;
    s->explode_on = t.explode_on, s->explode_gap = t.explode_gap, s->drop_rest = t.drop_rest, s->explode_small = t.explode_small;
}
int settings_mode_of(const Settings *s) {
    for (int m = 0; m < MODE_COUNT; m++) {
        Settings t = *s;
        settings_mode(&t, (SettingMode)m);
        bool same = true;
        for (int i = 0; i < SETTING_COUNT; i++) same = same && fabsf(value_at(&t, i) - value_at(s, i)) < 0.0006f * (SETTING[i].hi - SETTING[i].lo) + 1e-4f;
        if (same) return m;
    }
    return -1;
}

static float fit(int i, float v) {
    const SettingInfo *d = &SETTING[i];
    if (!(v == v)) v = d->start;
    v = v < d->lo ? d->lo : v > d->hi ? d->hi : v;
    return d->kind == K_SWITCH || d->kind == K_CHOICE ? floorf(v + 0.5f) : v;
}
void settings_clean(Settings *s) { for (int i = 0; i < SETTING_COUNT; i++) *setting_at(s, i) = fit(i, value_at(s, i)); }

bool setting_choice(int i, int choice, char *out, int cap) {
    const char *p = SETTING[i].help;
    if (SETTING[i].kind != K_CHOICE || choice < 0) return false;
    while (choice-- > 0) { p = strchr(p, '|'); if (!p) return false; p++; }
    snprintf(out, (size_t)cap, "%.*s", (int)strcspn(p, "|"), p);
    return true;
}
void setting_text(int i, float v, char *out, int cap) {
    switch (SETTING[i].kind) {
    case K_PERCENT: snprintf(out, (size_t)cap, "%.0f%%", (double)v * 100); break;
    case K_SECONDS: snprintf(out, (size_t)cap, SETTING[i].hi <= 20 ? "%.2f s" : "%.1f s", (double)v); break;
    case K_DEGREES: snprintf(out, (size_t)cap, "%.0f\xC2\xB0", (double)v); break;
    case K_SWITCH: snprintf(out, (size_t)cap, "%s", v > 0.5f ? "On" : "Off"); break;
    case K_CHOICE: if (setting_choice(i, (int)(v + 0.5f), out, cap)) break; /* fall through */
    default: snprintf(out, (size_t)cap, "%.1f", (double)v);
    }
}

int settings_write(const Settings *s, char *out, int cap) {
    int n = snprintf(out, (size_t)cap, "# Swarm settings. Change a value and save this file: Swarm reads it again at once.\n");
    for (int g = 0; g < SETTING_GROUPS; g++) {
        if (n < cap) n += snprintf(out + n, (size_t)(cap - n), "\n# %s\n", SETTING_GROUP_NAMES[g]);
        for (int i = 0; i < SETTING_COUNT; i++) {
            const SettingInfo *d = &SETTING[i];
            if ((int)d->group != g || n >= cap) continue;
            char note[260] = "";
            if (d->kind == K_CHOICE) {
                char one[64];
                int at = snprintf(note, sizeof note, "%s:", d->label);
                for (int c = 0; setting_choice(i, c, one, sizeof one) && at < (int)sizeof note; c++) at += snprintf(note + at, sizeof note - (size_t)at, "%s %d %s", c ? "," : "", c, one);
            } else if (d->kind == K_SWITCH) snprintf(note, sizeof note, "%s: 0 off, 1 on", d->label);
            else snprintf(note, sizeof note, "%s: %g to %g%s%s", d->label, (double)d->lo, (double)d->hi, d->help[0] ? ". " : "", d->help);
            n += snprintf(out + n, (size_t)(cap - n), "%-20s = %-8g # %s\n", d->name, (double)value_at(s, i), note);
        }
    }
    return n < cap ? n : cap - 1;
}

static char *trim(char *p) {
    while (isspace((unsigned char)*p)) p++;
    for (size_t n = strlen(p); n && isspace((unsigned char)p[n - 1]); n--) p[n - 1] = 0;
    return p;
}
int settings_read(Settings *s, const char *text, void (*more)(void *user, const char *name, const char *value), void *user) {
    int found = 0;
    while (text && *text) {
        char line[512];
        size_t n = strcspn(text, "\n");
        snprintf(line, sizeof line, "%.*s", (int)(n < sizeof line ? n : sizeof line - 1), text);
        text += n + (text[n] == '\n');
        char *is = strchr(line, '='), *note = strchr(line, '#');
        if (note) *note = 0;
        if (!is || (note && note < is)) continue;
        *is = 0;
        char *name = trim(line), *value = trim(is + 1);
        bool known = false;
        for (int i = 0; i < SETTING_COUNT && !known; i++) {
            if (strcmp(SETTING[i].name, name)) continue;
            known = true;
            char *end;
            float v = strtof(value, &end);
            if (end != value) *setting_at(s, i) = fit(i, v), found++;
        }
        if (!known && more && *name) more(user, name, value);
    }
    return found;
}

static float dice(unsigned *h) { *h ^= *h << 13, *h ^= *h >> 17, *h ^= *h << 5; return (float)(*h >> 8) / 16777216.0f; }
void settings_surprise(Settings *s, unsigned seed) {
    unsigned h = seed * 2654435761u | 1u;
    for (int i = 0; i < 4; i++) dice(&h);
    for (int i = 0; i < SETTING_COUNT; i++) {
        const SettingInfo *d = &SETTING[i];
        bool look = d->group == G_MOTION || d->group == G_LIGHT || d->group == G_COLORS || d->group == G_OWN_COLORS || d->group == G_CAMERA || d->group == G_SOUND;
        const char *n = d->name;
        bool also = !strcmp(n, "explode_kind") || !strcmp(n, "explode_swirl") || !strcmp(n, "shape_fuzz") || !strcmp(n, "shape_loose") || !strcmp(n, "shape_life") || !strcmp(n, "build_kind");
        if (!look && !also) continue;
        float *v = setting_at(s, i), a = dice(&h), b = dice(&h);
        *v = d->start;
        if (!strcmp(n, "color_theme")) *v = a < 0.55f ? 8 : 1 + floorf(b * 5.99f);      /* never the colors of the song: the change must show */
        else if (!strcmp(n, "color_full")) *v = 0.9f + 0.7f * b;
        else if (d->kind == K_CHOICE) { if (a < 0.5f) *v = floorf(b * (d->hi + 0.99f)); }
        else if (d->group == G_OWN_COLORS) { if (strstr(n, "_hue")) *v = b * 360; else if (strstr(n, "_full")) *v = 0.55f + 0.45f * b; }
        else if (d->kind == K_SWITCH || !strcmp(n, "cam_tilt") || !strcmp(n, "cam_far") || !strcmp(n, "light_all") || !strcmp(n, "light_even") || !strcmp(n, "sky_light")) continue;
        else if (a < 0.5f) {                        /* some values change, and most of them not to an end */
            float way = b < 0.5f ? d->lo - d->start : d->hi - d->start, far = fabsf(b - 0.5f) * 2;
            *v += way * far * 0.45f;
        }
    }
    settings_clean(s);
}
