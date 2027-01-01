/* vis_opts.c: the options of the visualiser, and their file (docs/plans/m4-audio-visualiser.md, section 2.7). */
#include "vis_opts.h"
#include "plat_file.h"
#include "plat_sync.h"

#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#define MAX_LINE 256
#define MAX_FILE (64 * 1024)

/* Each enum option is an int in VisOpts. */
typedef char vis_enum_is_int[sizeof(VisStyle) == sizeof(int) ? 1 : -1];

static const char *const STYLE[] = { "ascii", "particles", "phonk", "custom", "swarm", "off", NULL };
static const char *const SENS[] = { "auto", "low", "normal", "high", NULL };
static const char *const YESNO[] = { "yes", "no", NULL };
static const char *const LAYOUT[] = { "symmetric", "linear", "ring", NULL };
static const char *const CHARS[] = { "dense", "blocks", "dots", "simple", NULL };
static const char *const ACOL[] = { "spectrum", "white", "green", "amber", "aurora", "cover", NULL };
static const char *const DENSITY[] = { "normal", "fine", "large", NULL };
static const char *const FALL[] = { "normal", "fast", "slow", NULL };
static const char *const PCOL[] = { "cover", "blue", "violet", "pink", "amber", "green", "white", NULL };
static const char *const COUNT[] = { "normal", "few", "many", NULL };
static const char *const RING[] = { "line", "bars", "dots", NULL };
static const char *const BASS[] = { "normal", "low", "high", NULL };

#define X(id, key, label) key,
static const char *const PHLOOK[] = { VIS_LOOKS(X) NULL };
#undef X
static const char *const SWMODE[] = { "intense", "mild", NULL };
static const char *const NOYES[] = { "no", "yes", NULL };
static const char *const PHCOL[] = { "look", "cover", "gold", "red", "green", "blue", "violet", "white", NULL };
static const char *const PHSIZE[] = { "normal", "large", "largest", NULL };
static const char *const PHPLACE[] = { "middle", "higher", "lower", NULL };
static const char *const PHCEN[] = { "letters", "cover", "none", NULL };

typedef struct Key {
    const char *key;
    const char *const *values;
    size_t offset;
    bool is_bool;   /* a bool field: "yes" is true */
} Key;

#define E(k, v, f) { k, v, offsetof(VisOpts, f), false }
#define B(k, f) { k, YESNO, offsetof(VisOpts, f), true }
static const Key KEYS[] = {
    E("style", STYLE, style),
    E("sensitivity", SENS, sensitivity),
    B("idle", idle),
    E("ascii-layout", LAYOUT, ascii_layout),
    E("ascii-chars", CHARS, ascii_chars),
    E("ascii-colour", ACOL, ascii_colour),
    B("ascii-mirror", ascii_mirror),
    E("ascii-density", DENSITY, ascii_density),
    E("ascii-fall", FALL, ascii_fall),
    B("ascii-peaks", ascii_peaks),
    B("ascii-glow", ascii_glow),
    E("particles-colour", PCOL, particles_colour),
    E("particles-count", COUNT, particles_count),
    E("particles-ring", RING, particles_ring),
    E("particles-bass", BASS, particles_bass),
    B("particles-shake", particles_shake),
    E("swarm-mode", SWMODE, swarm_mode),
    E("phonk-look", PHLOOK, phonk_look),
    E("phonk-colour", PHCOL, phonk_colour),
    E("phonk-centre", PHCEN, phonk_centre),
    E("phonk-picture-size", PHSIZE, phonk_size),
    E("phonk-picture-place", PHPLACE, phonk_place),
    E("phonk-change", NOYES, phonk_change),
    B("phonk-timer", phonk_timer),
    B("phonk-smoke", phonk_smoke),
    B("phonk-camera", phonk_camera),
};
#undef E
#undef B
#define NKEYS ((int)(sizeof KEYS / sizeof KEYS[0]))

static int count_values(const char *const *v) {
    int n = 0;
    while (v[n]) n++;
    return n;
}

static int get_index(const VisOpts *o, const Key *k) {
    const char *p = (const char *)o + k->offset;
    if (k->is_bool) return *(const bool *)p ? 0 : 1;
    return *(const int *)p;
}

static void set_index(VisOpts *o, const Key *k, int v) {
    char *p = (char *)o + k->offset;
    if (k->is_bool) *(bool *)p = v == 0;
    else *(int *)p = v;
}

static const Key *find_key(const char *key) {
    for (int i = 0; i < NKEYS; i++)
        if (!strcmp(KEYS[i].key, key)) return &KEYS[i];
    return NULL;
}

void vis_opts_defaults(VisOpts *o) {
    memset(o, 0, sizeof *o);
    for (int i = 0; i < NKEYS; i++) set_index(o, &KEYS[i], 0);
}

bool vis_opts_set(VisOpts *o, const char *key, const char *value) {
    if (!o || !key || !value) return false;
    const Key *k = find_key(key);
    if (!k) return false;
    for (int v = 0; k->values[v]; v++) {
        if (!strcmp(k->values[v], value)) {
            set_index(o, k, v);
            return true;
        }
    }
    return false;
}

const char *vis_opts_get(const VisOpts *o, const char *key) {
    const Key *k = key ? find_key(key) : NULL;
    if (!k) return NULL;
    int v = get_index(o, k);
    return v >= 0 && v < count_values(k->values) ? k->values[v] : k->values[0];
}

int vis_opts_format(const VisOpts *o, char *text, int cap) {
    if (!text || cap < 1) return 0;
    int n = 0;
    for (int i = 0; i < NKEYS; i++) {
        const char *v = vis_opts_get(o, KEYS[i].key);
        int w = snprintf(text + n, (size_t)(cap - n), "%s=%s\n", KEYS[i].key, v);
        if (w < 0 || w >= cap - n) {
            text[0] = 0;
            return 0;
        }
        n += w;
    }
    return n;
}

static bool is_space(char c) { return c == ' ' || c == '\t'; }

/* One line without its end: trims the spaces and sets the option. */
static bool parse_line(VisOpts *o, const char *line, size_t len) {
    while (len && is_space(*line)) line++, len--;
    while (len && is_space(line[len - 1])) len--;
    if (!len || line[0] == '#') return false;
    const char *eq = memchr(line, '=', len);
    if (!eq) return false;
    size_t klen = (size_t)(eq - line), vlen = len - klen - 1;
    const char *val = eq + 1;
    while (klen && is_space(line[klen - 1])) klen--;
    while (vlen && is_space(*val)) val++, vlen--;
    char key[MAX_LINE + 1], value[MAX_LINE + 1];
    if (klen > MAX_LINE || vlen > MAX_LINE) return false;
    memcpy(key, line, klen);
    key[klen] = 0;
    memcpy(value, val, vlen);
    value[vlen] = 0;
    if (strlen(key) != klen || strlen(value) != vlen) return false;   /* a NUL byte in the line */
    return vis_opts_set(o, key, value);
}

int vis_opts_parse(VisOpts *o, const char *text, size_t n) {
    if (!o || !text) return 0;
    if (n >= 3 && (unsigned char)text[0] == 0xEF && (unsigned char)text[1] == 0xBB && (unsigned char)text[2] == 0xBF)
        text += 3, n -= 3;
    int set = 0;
    size_t i = 0;
    while (i < n) {
        size_t start = i;
        while (i < n && text[i] != '\n') i++;
        size_t len = i - start;
        if (len && text[start + len - 1] == '\r') len--;
        if (len <= MAX_LINE && parse_line(o, text + start, len)) set++;
        i++;   /* the LF */
    }
    return set;
}

bool vis_opts_load(VisOpts *o, const PlatChar *file) {
    vis_opts_defaults(o);
    if (!file) return false;
    PlatFile *f = plat_file_open(file, PLAT_OPEN_READ | PLAT_SHARE_READ | PLAT_SHARE_WRITE | PLAT_SHARE_DELETE);
    if (!f) return false;
    char *buf = malloc(MAX_FILE);
    size_t n = 0;
    bool ok = buf != NULL, more = false;
    while (ok && n < MAX_FILE) {
        uint32_t got = 0;
        if (!plat_file_read(f, buf + n, (uint32_t)(MAX_FILE - n), &got)) ok = false;
        else if (got == 0) break;
        n += got;
    }
    if (ok && n == MAX_FILE) {
        char extra;
        uint32_t got = 0;
        more = plat_file_read(f, &extra, 1, &got) && got > 0;
    }
    plat_file_close(f);
    if (ok) {
        if (more) {   /* the file is cut: the last line can be a part of a line */
            while (n && buf[n - 1] != '\n') n--;
        }
        vis_opts_parse(o, buf, n);
    }
    free(buf);
    return ok;
}

bool vis_opts_save(const VisOpts *o, const PlatChar *file) {
    if (!o || !file) return false;
    char text[2048];
    int n = vis_opts_format(o, text, (int)sizeof text);
    if (n <= 0) return false;
#ifndef __APPLE__
    size_t flen = wcslen(file);
#else
    size_t flen = strlen(file);
#endif
    PlatChar *tmp = malloc((flen + 32) * sizeof(PlatChar));
    if (!tmp) return false;
#ifndef __APPLE__
    swprintf(tmp, flen + 32, L"%ls.%lu.tmp", file, (unsigned long)plat_process_id());
    PlatFile *f = plat_file_open(tmp, PLAT_OPEN_WRITE | PLAT_CREATE_ALWAYS);
#else
    snprintf(tmp, flen + 32, "%s.%lu.tmp", file, (unsigned long)plat_process_id());
    PlatFile *f = plat_file_open(tmp, PLAT_OPEN_WRITE | PLAT_CREATE_NEW);
    if (!f) { free(tmp); return false; }
#endif
    bool ok = f != NULL;
    if (ok) {
        ok = plat_file_write_all(f, text, (size_t)n) && plat_file_flush(f);
        plat_file_close(f);
    }
    if (ok) ok = plat_move(tmp, file, PLAT_MOVE_REPLACE);
    if (!ok) plat_delete_file(tmp);
    free(tmp);
    return ok;
}

int vis_opts_key_count(void) { return NKEYS; }
const char *vis_opts_key(int key) { return key >= 0 && key < NKEYS ? KEYS[key].key : NULL; }
int vis_opts_value_count(int key) { return key >= 0 && key < NKEYS ? count_values(KEYS[key].values) : 0; }
const char *vis_opts_value_name(int key, int value) {
    if (key < 0 || key >= NKEYS || value < 0 || value >= count_values(KEYS[key].values)) return NULL;
    return KEYS[key].values[value];
}
