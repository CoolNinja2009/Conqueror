/* icons.c: Conqueror's own folder, drive and place icons, and the icons people give folders (see icons.h).
 *
 * res/icons.pack holds whole folders in each colour ("base/blue"), emblems as masks ("emb/music") and whole
 * icons ("obj/drive"). A library folder is made here: the emblem is pressed into the folder's front as
 * tools/make_folder_icons.py does it for its preview (a light edge below the emblem, a fill in a darker tone of
 * the folder, a thin shadow along its top edges). In the Colourful style, a small icon with an emblem is a tile
 * ("tile/blue") with the glyph ("glyph/music") on it. Each picture is made once for each size and kept: 64, 128
 * or 256 px, or the exact pixel size up to 32 px, so that small icons are sharp. All are scaled down from 256 with
 * the alpha as the weight. */
#include "app.h"
#include "icons.h"
#include "db.h"
#include "util.h"
#include "rpath.h"
#include "plat/plat_file.h"
#include "plat/plat_paths.h"
#include "plat/plat_shell.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wctype.h>

#include "icons_table.h"

int               icons_colour_count(void) { return countof(icon_colours); }
const IconColour *icons_colour(int i) { return i >= 0 && i < countof(icon_colours) ? &icon_colours[i] : NULL; }
int               icons_emblem_count(void) { return countof(icon_emblems); }
const IconEmblem *icons_emblem(int i) { return i >= 0 && i < countof(icon_emblems) ? &icon_emblems[i] : NULL; }

static const IconColour *colour_by_key(const char *key, size_t n) {
    for (int i = 0; i < countof(icon_colours); i++)
        if (strlen(icon_colours[i].key) == n && !strncmp(icon_colours[i].key, key, n)) return &icon_colours[i];
    return NULL;
}

static bool emblem_known(const char *key) {
    for (int i = 0; i < countof(icon_emblems); i++)
        if (!strcmp(icon_emblems[i].key, key)) return true;
    return false;
}

/* ---- the pack ------------------------------------------------------------------------------------------------ */

enum { PACK_RGBA = 0, PACK_MASK = 1, PACK_SIZE = 256 };

static const unsigned char *pack;
static int pack_size, pack_count;
static bool pack_tried;

static uint32_t u32_at(const unsigned char *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

static bool pack_open(void) {
    if (pack_tried) return pack != NULL;
    pack_tried = true;
    int size = 0;
    const unsigned char *p = plat_shell_app_data(3, &size);
    if (!p || size < 12 || memcmp(p, "CQIC", 4) || u32_at(p + 4) != 1) return false;
    int count = (int)u32_at(p + 8);
    if (count <= 0 || 12 + (int64_t)count * 44 > size) return false;
    pack = p;
    pack_size = size;
    pack_count = count;
    return true;
}

/* The decoded pixels of an entry (RGBA8, 256 x 256), malloc'd; NULL when it is not in the pack. */
static unsigned char *pack_pixels(const char *name) {
    if (!pack_open()) return NULL;
    for (int i = 0; i < pack_count; i++) {
        const unsigned char *e = pack + 12 + i * 44;
        if (strncmp((const char *)e, name, 32)) continue;
        uint32_t at = u32_at(e + 36), n = u32_at(e + 40);
        if ((int64_t)at + n > pack_size) return NULL;
        int w = 0, h = 0;
        unsigned char *px = bare_image_decode(pack + at, (int)n, &w, &h);
        if (px && (w != PACK_SIZE || h != PACK_SIZE)) { free(px); px = NULL; }
        return px;
    }
    return NULL;
}

/* ---- making pictures ----------------------------------------------------------------------------------------- */

/* The last folder colour decoded: the picker makes every emblem in one colour, so it is decoded once. */
static char base_key[32];
static unsigned char *base_px;

static unsigned char *base_copy(const char *colour) {
    if (!base_px || strcmp(base_key, colour)) {
        free(base_px);
        char name[48];
        snprintf(name, sizeof name, "base/%s", colour);
        base_px = pack_pixels(name);
        snprintf(base_key, sizeof base_key, "%s", base_px ? colour : "");
    }
    if (!base_px) return NULL;
    unsigned char *px = malloc(PACK_SIZE * PACK_SIZE * 4);
    if (px) memcpy(px, base_px, PACK_SIZE * PACK_SIZE * 4);
    return px;
}

static float chan(uint32_t rgb, int shift) { return (float)((rgb >> shift) & 255); }

/* Presses the emblem into the folder (keep it the same as press() in tools/make_folder_icons.py). */
static void press(unsigned char *px, const unsigned char *mask, const IconColour *c) {
    const int n = PACK_SIZE;
    for (int y = 0; y < n; y++) {
        float t = (float)(y - ICON_EMBLEM_TOP) / ICON_EMBLEM_SIZE;
        t = t < 0 ? 0 : t > 1 ? 1 : t;
        float fill[3];
        for (int k = 0; k < 3; k++) {
            int shift = 16 - 8 * k;
            fill[k] = chan(c->emb_top, shift) * (1 - t) + chan(c->emb_bottom, shift) * t;
        }
        for (int x = 0; x < n; x++) {
            float m = mask[(y * n + x) * 4] / 255.0f;
            float up = y >= 2 ? mask[((y - 2) * n + x) * 4] / 255.0f : 0;
            float below = up - m;               /* the emblem two pixels up, and not here: its light edge */
            float top = m - up;                 /* here, and not two pixels up: its top edge */
            unsigned char *p = px + (y * n + x) * 4;
            if (m <= 0 && below <= 0) continue;
            float a = p[3] / 255.0f;
            float rgb[3] = { (float)p[0], (float)p[1], (float)p[2] };
            if (below > 0) {
                float w = below * 0.55f * a;
                for (int k = 0; k < 3; k++) rgb[k] = rgb[k] * (1 - w) + 255 * w;
            }
            float f = m * 0.92f;
            for (int k = 0; k < 3; k++) rgb[k] = rgb[k] * (1 - f) + fill[k] * f;
            if (top > 0)
                for (int k = 0; k < 3; k++) rgb[k] *= 1 - top * 0.22f;
            for (int k = 0; k < 3; k++) p[k] = (unsigned char)(rgb[k] + 0.5f);
        }
    }
}

/* Half the size, with the alpha as the weight, so the edges do not go dark. */
static unsigned char *halve(const unsigned char *px, int n) {
    int h = n / 2;
    unsigned char *out = malloc((size_t)h * h * 4);
    if (!out) return NULL;
    for (int y = 0; y < h; y++)
        for (int x = 0; x < h; x++) {
            float sum[3] = { 0 }, asum = 0;
            for (int dy = 0; dy < 2; dy++)
                for (int dx = 0; dx < 2; dx++) {
                    const unsigned char *p = px + ((y * 2 + dy) * n + x * 2 + dx) * 4;
                    float a = p[3];
                    asum += a;
                    for (int k = 0; k < 3; k++) sum[k] += p[k] * a;
                }
            unsigned char *o = out + (y * h + x) * 4;
            for (int k = 0; k < 3; k++) o[k] = asum > 0 ? (unsigned char)(sum[k] / asum + 0.5f) : 0;
            o[3] = (unsigned char)(asum / 4 + 0.5f);
        }
    return out;
}

/* n x n to m x m (m < n < 2m): each pixel of the result is the mean of the area it covers, with the alpha as the
 * weight. */
static unsigned char *shrink(const unsigned char *px, int n, int m) {
    unsigned char *out = malloc((size_t)m * m * 4);
    if (!out) return NULL;
    float step = (float)n / m;
    for (int y = 0; y < m; y++) {
        float y0 = y * step, y1 = y0 + step;
        for (int x = 0; x < m; x++) {
            float x0 = x * step, x1 = x0 + step;
            float sum[3] = { 0 }, asum = 0, wsum = 0;
            for (int sy = (int)y0; sy < n && sy < y1; sy++) {
                float wy = (sy + 1 < y1 ? sy + 1 : y1) - (sy > y0 ? sy : y0);
                for (int sx = (int)x0; sx < n && sx < x1; sx++) {
                    float w = wy * ((sx + 1 < x1 ? sx + 1 : x1) - (sx > x0 ? sx : x0));
                    const unsigned char *p = px + (sy * n + sx) * 4;
                    float a = p[3] * w;
                    asum += a;
                    wsum += w;
                    for (int k = 0; k < 3; k++) sum[k] += p[k] * a;
                }
            }
            unsigned char *o = out + (y * m + x) * 4;
            for (int k = 0; k < 3; k++) o[k] = asum > 0 ? (unsigned char)(sum[k] / asum + 0.5f) : 0;
            o[3] = wsum > 0 ? (unsigned char)(asum / wsum + 0.5f) : 0;
        }
    }
    return out;
}

/* 256 px pixels to an image of `level` px; frees px. */
static BareImage image_at(unsigned char *px, int level) {
    int n = PACK_SIZE;
    while (px && n / 2 >= level) {
        unsigned char *half = halve(px, n);
        free(px);
        px = half;
        n /= 2;
    }
    if (px && n > level) {
        unsigned char *exact = shrink(px, n, level);
        free(px);
        px = exact;
        n = level;
    }
    BareImage img = px ? bare_image_from_pixels(n, n, px) : 0;
    free(px);
    return img;
}

static int level_for(float px) {
    float need = px * bare_pixel_scale();
    if (need <= 32) return need < 8 ? 8 : (int)(need + 0.99f);
    return need <= 64 ? 64 : need <= 128 ? 128 : 256;
}

/* ---- the style ------------------------------------------------------------------------------------------------ */

static int style = ICON_STYLE_COLOURFUL;

int icons_style(void) { return style; }

void icons_set_style(int s) {
    if (s == style || s < ICON_STYLE_COLOURFUL || s > ICON_STYLE_WINDOWS) return;
    if (s == ICON_STYLE_WINDOWS && !icons_windows_count()) return;
    style = s;
    db_set_text("folder_icons.style", s == ICON_STYLE_CLASSIC ? "classic" : s == ICON_STYLE_WINDOWS ? "windows" : "colourful");
}

/* A tile can replace the folder: an emblem, and a small icon. */
static bool tile_for(const char *spec, float px) { return strchr(spec, '/') && px <= 32; }

/* ---- the cache of made pictures --------------------------------------------------------------------------- */

typedef struct Made { char *key; int level; BareImage img; } Made;
static Made made[1024];
static int made_count;

/* A few pictures each frame, so that opening the picker never holds a frame up. */
static double budget_time = -1;
static int budget_used;

static bool budget_take(void) {
    double now = bare_time();
    if (now != budget_time) { budget_time = now; budget_used = 0; }
    if (budget_used >= 8) { bare_wake(); return false; }
    budget_used++;
    return true;
}

static uint32_t hash_key(const char *key, int level) {
    uint32_t h = 2166136261u ^ (uint32_t)level;
    for (const char *s = key; *s; s++) h = (h ^ (unsigned char)*s) * 16777619u;
    return h;
}

/* Pictures taken out of the table. A frame can still draw them, so they are freed at the next eviction. */
static BareImage retired[countof(made)];
static int retired_count;

static void made_evict(void) {
    for (int i = 0; i < retired_count; i++) bare_image_free(retired[i]);
    retired_count = 0;
    for (int i = 0; i < countof(made); i++) {
        if (!made[i].key) continue;
        if (made[i].img) retired[retired_count++] = made[i].img;
        free(made[i].key);
        made[i].key = NULL;
        made[i].img = 0;
    }
    made_count = 0;
}

static Made *made_find(const char *key, int level, bool add) {
    if (add && made_count >= countof(made) * 3 / 4) made_evict();
    uint32_t h = hash_key(key, level);
    for (int k = 0; k < countof(made); k++) {
        Made *m = &made[(h + (uint32_t)k) & (countof(made) - 1)];
        if (!m->key) {
            if (!add || made_count >= countof(made) * 3 / 4) return NULL;
            m->key = _strdup(key);
            if (!m->key) return NULL;
            m->level = level;
            made_count++;
            return m;
        }
        if (m->level == level && !strcmp(m->key, key)) return m;
    }
    return NULL;
}

static BareImage make_folder(const char *spec, int level) {
    const char *slash = strchr(spec, '/');
    size_t clen = slash ? (size_t)(slash - spec) : strlen(spec);
    const IconColour *c = colour_by_key(spec, clen);
    if (!c) return 0;
    unsigned char *px = base_copy(c->key);
    if (!px) return 0;
    if (slash && slash[1]) {
        char name[48];
        snprintf(name, sizeof name, "emb/%s", slash + 1);
        unsigned char *mask = pack_pixels(name);
        if (mask) press(px, mask, c);
        free(mask);
    }
    return image_at(px, level);
}

/* Puts the glyph on the tile (keep it the same as on_tile() in tools/make_folder_icons.py). */
static BareImage make_tile(const char *spec, int level) {
    const char *slash = strchr(spec, '/');
    const IconColour *c = slash ? colour_by_key(spec, (size_t)(slash - spec)) : NULL;
    if (!c) return 0;
    char name[48];
    snprintf(name, sizeof name, "tile/%s", c->key);
    unsigned char *px = pack_pixels(name);
    snprintf(name, sizeof name, "glyph/%s", slash + 1);
    unsigned char *mask = px ? pack_pixels(name) : NULL;
    if (mask)
        for (int i = 0; i < PACK_SIZE * PACK_SIZE; i++) {
            float m = mask[i * 4] / 255.0f;
            if (m <= 0) continue;
            unsigned char *p = px + i * 4;
            for (int k = 0; k < 3; k++) p[k] = (unsigned char)(p[k] * (1 - m) + chan(c->glyph, 16 - 8 * k) * m + 0.5f);
        }
    free(mask);
    return image_at(px, level);
}

static BareImage library_folder(const char *spec, float px, bool tile) {
    if (!spec || !spec[0]) return 0;
    int level = level_for(px);
    char key[80];
    snprintf(key, sizeof key, "%s%s", tile ? "tile:" : "", spec);
    Made *m = made_find(key, level, false);
    if (m) return m->img;
    if (!budget_take()) return 0;
    m = made_find(key, level, true);
    BareImage img = tile ? make_tile(spec, level) : make_folder(spec, level);
    if (m) m->img = img;   /* the cache is full: made each time (it never is) */
    return img;
}

BareImage icons_folder(const char *spec, float px) {
    return library_folder(spec, px, style == ICON_STYLE_COLOURFUL && spec && tile_for(spec, px));
}

BareImage icons_object(const char *name, float px) {
    char key[48];
    snprintf(key, sizeof key, "obj/%s", name);
    int level = level_for(px);
    Made *m = made_find(key, level, false);
    if (m) return m->img;
    if (!budget_take()) return 0;
    m = made_find(key, level, true);
    BareImage img = image_at(pack_pixels(key), level);
    if (m) m->img = img;
    return img;
}

/* ---- the icons of Windows --------------------------------------------------------------------------------------- */

static const char *const lib_names[PLAT_ICON_LIBS] = { "imageres", "shell32" };

/* The folders of Windows, which lead the list. */
static const struct { int id; const char *label; } win_folders[] = {
    { 3, "Folder" }, { 183, "Desktop" }, { 112, "Documents" }, { 184, "Downloads" }, { 108, "Music" }, { 113, "Pictures" },
    { 189, "Videos" }, { 198, "3D objects" }, { 1040, "OneDrive" }, { 190, "Teal folder" }, { 10, "Blue-green" },
    { 9, "Gray folder" }, { 5, "Dark folder" }, { 6, "Open folder" }, { 5325, "File Explorer" }, { 174, "ZIP folder" },
    { 175, "Compressed" }, { 178, "Shared" }, { 129, "Fonts" }, { 1025, "Search" }, { 166, "Checked" }, { 73, "Web folder" },
    { 143, "Network" }, { 5353, "History" }, { 5304, "Files" },
};
/* Icons of Windows 11 that show nothing, or almost nothing. */
static const int win_blank[PLAT_ICON_LIBS][13] = { { 14, 17, 1015, 1017, 1018, 119, 121, 1013, 1301, 1302, 1303, 5365, 5369 }, { 50, 51, 52, 53 } };

static WindowsIcon win_icons[1024];
static int win_count = -1;

static void win_load(void) {
    win_count = 0;
    static int ids[PLAT_ICON_LIBS][512];
    int n[PLAT_ICON_LIBS];
    for (int l = 0; l < PLAT_ICON_LIBS; l++) n[l] = plat_shell_library_icons(l, ids[l], countof(ids[l]));
    for (int f = 0; f < countof(win_folders); f++)
        for (int i = 0; i < n[PLAT_ICONS_IMAGERES]; i++)
            if (ids[PLAT_ICONS_IMAGERES][i] == win_folders[f].id)
                win_icons[win_count++] = (WindowsIcon){ PLAT_ICONS_IMAGERES, win_folders[f].id, win_folders[f].label, "Folders" };
    for (int l = 0; l < PLAT_ICON_LIBS; l++)
        for (int i = 0; i < n[l] && win_count < countof(win_icons); i++) {
            bool skip = false;
            for (int k = 0; k < countof(win_blank[l]); k++) skip |= win_blank[l][k] == ids[l][i];
            for (int f = 0; f < countof(win_folders) && l == PLAT_ICONS_IMAGERES; f++) skip |= win_folders[f].id == ids[l][i];
            if (!skip) win_icons[win_count++] = (WindowsIcon){ l, ids[l][i], NULL, l == PLAT_ICONS_IMAGERES ? "System" : "Classic" };
        }
}

int icons_windows_count(void) {
    if (win_count < 0) win_load();
    return win_count;
}

const WindowsIcon *icons_windows(int i) { return i >= 0 && i < icons_windows_count() ? &win_icons[i] : NULL; }

void icons_windows_spec(const WindowsIcon *w, char *spec, size_t cap) {
    snprintf(spec, cap, "win:%s/%d", lib_names[w->lib], w->id);
}

/* Reads "win:<library>/<number>". */
static bool win_parse(const char *spec, int *lib, int *id) {
    if (strncmp(spec, "win:", 4)) return false;
    for (int l = 0; l < PLAT_ICON_LIBS; l++) {
        size_t n = strlen(lib_names[l]);
        if (strncmp(spec + 4, lib_names[l], n) || spec[4 + n] != '/') continue;
        *lib = l;
        *id = atoi(spec + 5 + n);
        return *id > 0;
    }
    return false;
}

const WindowsIcon *icons_windows_find(const char *spec) {
    int lib, id;
    if (!win_parse(spec, &lib, &id)) return NULL;
    for (int i = 0; i < icons_windows_count(); i++)
        if (win_icons[i].lib == lib && win_icons[i].id == id) return &win_icons[i];
    return NULL;
}

static BareImage windows_image(const char *spec, float px) {
    int lib, id, level = level_for(px);
    if (!win_parse(spec, &lib, &id)) return 0;
    Made *m = made_find(spec, level, false);
    if (m) return m->img;
    if (!budget_take()) return 0;
    m = made_find(spec, level, true);
    unsigned char *rgba = plat_shell_library_icon(lib, id, level);
    BareImage img = rgba ? bare_image_from_pixels(level, level, rgba) : 0;
    free(rgba);
    if (m) m->img = img;
    return img;
}

BareImage icons_spec(const char *spec, float px) {
    if (!spec) return 0;
    if (!strncmp(spec, "win:", 4)) return windows_image(spec, px);
    /* an icon that the user set: it looks the same in each style */
    if (!strncmp(spec, "lib:", 4)) return library_folder(spec + 4, px, tile_for(spec + 4, px));
    if (!strncmp(spec, "file:", 5)) {
        int level = level_for(px);
        /* the middle square of the picture */
        return bare_picture(spec + 5, .width = level, .height = level, .still = true);
    }
    return 0;
}

/* ---- the icons people chose ---------------------------------------------------------------------------------- */

typedef struct Own { wchar_t *path; char *spec; } Own;
static Own *own;
static int own_count, own_cap;

static void norm(const wchar_t *path, wchar_t *out, int cap) {
    if (!path_normalize(out, cap, path)) {
        wcsncpy(out, path, (size_t)cap - 1);
        out[cap - 1] = 0;
    }
}

static int own_find(const wchar_t *n) {
    for (int i = 0; i < own_count; i++)
        if (!plat_path_cmp(own[i].path, n)) return i;
    return -1;
}

static bool own_put(const wchar_t *n, const char *spec) {
    int i = own_find(n);
    if (i >= 0) {
        char *s = _strdup(spec);
        if (!s) return false;
        free(own[i].spec);
        own[i].spec = s;
        return true;
    }
    if (own_count == own_cap) {
        int cap = own_cap ? own_cap * 2 : 16;
        Own *o = realloc(own, sizeof *o * (size_t)cap);
        if (!o) return false;
        own = o;
        own_cap = cap;
    }
    Own *o = &own[own_count];
    o->path = w_dup(n);
    o->spec = _strdup(spec);
    if (!o->path || !o->spec) { free(o->path); free(o->spec); return false; }
    own_count++;
    return true;
}

static void own_drop(const wchar_t *n) {
    int i = own_find(n);
    if (i < 0) return;
    free(own[i].path);
    free(own[i].spec);
    own[i] = own[--own_count];
}

static bool load_job(sqlite3 *db, void *ctx) {
    (void)ctx;
    sqlite3_stmt *st;
    if (sqlite3_prepare_v2(db, "SELECT path, spec FROM folder_icons", -1, &st, NULL) != SQLITE_OK) return false;
    while (sqlite3_step(st) == SQLITE_ROW) {
        const char *p = (const char *)sqlite3_column_text(st, 0), *s = (const char *)sqlite3_column_text(st, 1);
        if (!p || !s || !s[0]) continue;
        wchar_t *w = w_dup_u8(p);
        if (w) own_put(w, s);
        free(w);
    }
    sqlite3_finalize(st);
    return true;
}

void icons_load(void) {
    char v[16];
    if (db_get_text("folder_icons.style", v, sizeof v)) {
        style = !strcmp(v, "classic") ? ICON_STYLE_CLASSIC : ICON_STYLE_COLOURFUL;
        if (!strcmp(v, "windows") && icons_windows_count()) style = ICON_STYLE_WINDOWS;
    }
    db_call(load_job, NULL);
}

typedef struct SetJob { char *path, *spec; } SetJob;

static bool set_job(sqlite3 *db, void *ctx) {
    SetJob *j = ctx;
    sqlite3_stmt *st;
    const char *sql = j->spec ? "INSERT INTO folder_icons (path, spec, updated_at) VALUES (?, ?, ?) "
                                "ON CONFLICT(path) DO UPDATE SET spec = excluded.spec, updated_at = excluded.updated_at"
                              : "DELETE FROM folder_icons WHERE path = ?";
    if (sqlite3_prepare_v2(db, sql, -1, &st, NULL) != SQLITE_OK) return false;
    sqlite3_bind_text(st, 1, j->path, -1, SQLITE_STATIC);
    if (j->spec) {
        sqlite3_bind_text(st, 2, j->spec, -1, SQLITE_STATIC);
        sqlite3_bind_int64(st, 3, db_now());
    }
    bool ok = sqlite3_step(st) == SQLITE_DONE;
    sqlite3_finalize(st);
    return ok;
}

static void set_done(void *ctx) {
    SetJob *j = ctx;
    free(j->path);
    free(j->spec);
    free(j);
}

/* The person's picture, copied into <state folder>\icons, named by its contents, so the same picture is kept
 * once. The copy's UTF-8 path goes to out. */
static bool copy_picture(const wchar_t *src, char *out, size_t cap) {
    PlatFile *f = plat_file_open(src, PLAT_OPEN_READ | PLAT_SHARE_READ | PLAT_SHARE_DELETE);
    if (!f) return false;
    uint64_t size = 0;
    unsigned char *data = NULL;
    bool ok = plat_file_size(f, &size) && size > 0 && size <= 32u << 20 && (data = malloc((size_t)size)) &&
              plat_file_read_all(f, data, (size_t)size);
    plat_file_close(f);
    if (!ok) { free(data); return false; }

    uint64_t h = 1469598103934665603ull;
    for (uint64_t i = 0; i < size; i++) h = (h ^ data[i]) * 1099511628211ull;
    const wchar_t *dot = wcsrchr(path_leaf(src), L'.');
    wchar_t ext[12] = L".png";
    if (dot && wcslen(dot) < countof(ext)) {
        wcscpy(ext, dot);
        for (wchar_t *e = ext; *e; e++) *e = (wchar_t)towlower(*e);
    }
    wchar_t state[PLAT_PATH_MAX], dir[PLAT_PATH_MAX], dest[PLAT_PATH_MAX];
    if (!path_parent(db_file(), state, countof(state)) || !path_join(dir, countof(dir), state, L"icons")) {
        free(data);
        return false;
    }
    plat_make_dirs(dir);
    _snwprintf(dest, countof(dest), L"%ls" PLAT_SEPW L"%016llx%ls", dir, (unsigned long long)h, ext);
    dest[countof(dest) - 1] = 0;
    if (plat_attrs(dest) == PLAT_ATTR_INVALID) {
        PlatFile *w = plat_file_open(dest, PLAT_OPEN_WRITE | PLAT_CREATE_ALWAYS);
        ok = w && plat_file_write_all(w, data, (size_t)size);
        if (w) plat_file_close(w);
        if (!ok) plat_delete_file(dest);
    }
    free(data);
    if (ok) u8_from_w(out, (int)cap, dest, -1);
    return ok;
}

/* Keeps a spec for a normalised path, in memory and in the database. */
static bool store(const wchar_t *n, const char *spec) {
    bool clear = !spec || !spec[0];
    if (clear) own_drop(n);
    else if (!own_put(n, spec)) return false;

    SetJob *j = calloc(1, sizeof *j);
    if (!j) return true;
    char u[ADDR_MAX * 3];
    u8_from_w(u, sizeof u, n, -1);
    j->path = _strdup(u);
    j->spec = clear ? NULL : _strdup(spec);
    if (!j->path || (!clear && !j->spec)) { set_done(j); return true; }
    db_post(set_job, j, set_done);
    return true;
}

bool icons_set(const wchar_t *path, const char *spec) {
    wchar_t n[ADDR_MAX];
    norm(path, n, countof(n));
    char stored[PLAT_PATH_MAX * 3 + 8];
    if (spec && !strncmp(spec, "file:", 5)) {
        wchar_t *src = w_dup_u8(spec + 5);
        char copy[PLAT_PATH_MAX * 3];
        bool ok = src && copy_picture(src, copy, sizeof copy);
        free(src);
        if (!ok) return false;
        snprintf(stored, sizeof stored, "file:%s", copy);
        spec = stored;
    }
    return store(n, spec);
}

void icons_moved_many(const wchar_t *const *from, const wchar_t *const *to, int n) {
    int had = own_count;
    if (!had) return;
    wchar_t **olds = calloc((size_t)had, sizeof *olds), **news = calloc((size_t)had, sizeof *news);
    char **specs = calloc((size_t)had, sizeof *specs);
    size_t *best = calloc((size_t)had, sizeof *best);   /* a folder and a folder in it: the inner one tells the new place of what is in it */
    /* each folder with an icon that moved, and the folders in it: all new places come from the places before the step */
    for (int k = 0; olds && news && specs && best && k < n; k++) {
        if (!from[k] || !to[k] || !wcscmp(from[k], to[k])) continue;
        wchar_t a[ADDR_MAX], b[ADDR_MAX], moved[ADDR_MAX];
        norm(from[k], a, countof(a));
        norm(to[k], b, countof(b));
        size_t len = wcslen(a), lb = wcslen(b);
        if (len && a[len - 1] == PLAT_SEP) len--;              /* the root of a drive ends in a separator: a new drive letter */
        if (lb && b[lb - 1] == PLAT_SEP) b[lb - 1] = 0;
        for (int i = 0; i < had; i++) {
            const wchar_t *p = own[i].path;
            if ((news[i] && len <= best[i]) || plat_path_ncmp(p, a, len) || (p[len] && p[len] != PLAT_SEP)) continue;
            _snwprintf(moved, countof(moved), L"%ls%ls", b, p + len);
            moved[countof(moved) - 1] = 0;
            wchar_t *place = w_dup(moved);
            if (!place) continue;
            free(news[i]);
            news[i] = place;
            best[i] = len;
            if (!olds[i]) olds[i] = w_dup(p);
            if (!specs[i]) specs[i] = _strdup(own[i].spec);
        }
    }
    /* the old places go first: one of them can be the new place of another folder */
    for (int pass = 0; olds && news && specs && pass < 2; pass++)
        for (int i = 0; i < had; i++)
            if (olds[i] && news[i] && specs[i]) store(pass ? news[i] : olds[i], pass ? specs[i] : NULL);
    for (int i = 0; i < had; i++) {
        if (olds) free(olds[i]);
        if (news) free(news[i]);
        if (specs) free(specs[i]);
    }
    free(olds);
    free(news);
    free(specs);
    free(best);
}

void icons_moved(const wchar_t *from, const wchar_t *to) { icons_moved_many(&from, &to, 1); }

bool icons_get(const wchar_t *path, char *spec, size_t cap) {
    if (!own_count) return false;
    wchar_t n[ADDR_MAX];
    norm(path, n, countof(n));
    int i = own_find(n);
    if (i < 0) return false;
    snprintf(spec, cap, "%s", own[i].spec);
    return true;
}

/* ---- what each place shows -------------------------------------------------------------------------------- */

static const char *place_emblem(const wchar_t *n) {
    for (int i = 0; i < app.place_count; i++)
        if (!plat_path_cmp(app.places[i].path, n) && app.places[i].key) return app.places[i].key;
    return NULL;
}

static bool parent_is(const wchar_t *child, const wchar_t *dir, size_t dlen) {
    if (plat_path_ncmp(child, dir, dlen)) return false;
    const wchar_t *rest = child + dlen;
    if (dlen && dir[dlen - 1] != PLAT_SEP) {
        if (*rest != PLAT_SEP) return false;
        rest++;
    }
    return *rest && !wcschr(rest, PLAT_SEP);
}

bool icons_dir_special(const wchar_t *dir) {
    if (!dir) return false;
    size_t dlen = wcslen(dir);
    while (dlen > PLAT_ROOT_LEN && dir[dlen - 1] == PLAT_SEP) dlen--;
    for (int i = 0; i < app.place_count; i++)
        if (parent_is(app.places[i].path, dir, dlen)) return true;
    for (int i = 0; i < own_count; i++)
        if (parent_is(own[i].path, dir, dlen)) return true;
    return false;
}

/* The pictures of Conqueror, or 0 when the look has line icons. An icon that the user chose always shows. */
/* The icon of Windows for a known folder ("music"), a drive or a place. */
static const struct { const char *name, *spec; } win_places[] = {
    { "desktop", "win:imageres/183" }, { "documents", "win:imageres/112" }, { "downloads", "win:imageres/184" },
    { "music", "win:imageres/108" }, { "pictures", "win:imageres/113" }, { "videos", "win:imageres/189" },
    { "drive", "win:imageres/32" }, { "drive-usb", "win:imageres/32" }, { "drive-system", "win:imageres/36" },
    { "drive-network", "win:imageres/33" }, { "drive-optical", "win:imageres/30" }, { "pc", "win:imageres/109" },
    { "network", "win:imageres/25" }, { "home", "win:shell32/51380" },
};

/* The style Windows: the picture for a name. False when Windows does not have it, so the picture of Conqueror shows. *out can be 0
 * for a frame, while the picture is made. */
static bool windows_style(const char *name, float px, BareImage *out) {
    if (style != ICON_STYLE_WINDOWS) return false;
    const char *spec = NULL;
    for (int i = 0; name && i < countof(win_places); i++) if (!strcmp(win_places[i].name, name)) spec = win_places[i].spec;
    if (!spec) return false;
    *out = windows_image(spec, px);
    return *out || !made_find(spec, level_for(px), false);
}

static BareImage folder_picture(const char *spec, float px) {
    if (L.lines) return 0;
    BareImage img;
    const char *slash = strchr(spec, '/');
    if (slash && windows_style(slash + 1, px, &img)) return img;
    if (style == ICON_STYLE_WINDOWS && ((img = windows_image("win:imageres/3", px)) || !made_find("win:imageres/3", level_for(px), false))) return img;
    return icons_folder(spec, px);
}
BareImage icons_plain(float px) { return folder_picture("blue", px); }

BareImage icons_window(const char *name, float px) {
    BareImage img;
    if (L.lines) return 0;
    return windows_style(name, px, &img) ? img : icons_object(name, px);
}

static BareImage own_icon(const wchar_t *n, float px) {
    int i = own_count ? own_find(n) : -1;
    return i >= 0 ? icons_spec(own[i].spec, px) : 0;
}

/* The spec of the icon of a known folder: its colour (by the style) and its emblem. */
static bool emblem_spec(const char *emblem, char *spec, size_t cap) {
    if (!emblem || !emblem_known(emblem)) return false;
    const char *colour = "blue";
    if (style == ICON_STYLE_COLOURFUL)
        for (int i = 0; i < countof(icon_places); i++)
            if (!strcmp(icon_places[i].place, emblem)) colour = icon_places[i].colour;
    snprintf(spec, cap, "%s/%s", colour, emblem);
    return true;
}

static bool place_spec(const wchar_t *n, char *spec, size_t cap) {
    return emblem_spec(place_emblem(n), spec, cap);
}

bool icons_place_spec(const wchar_t *path, char *spec, size_t cap) {
    wchar_t n[ADDR_MAX];
    norm(path, n, countof(n));
    return place_spec(n, spec, cap);
}

BareImage icons_for_folder(const wchar_t *path, float px) {
    wchar_t n[ADDR_MAX];
    norm(path, n, countof(n));
    BareImage img = own_icon(n, px);
    if (img) return img;
    char spec[48];
    return folder_picture(place_spec(n, spec, sizeof spec) ? spec : "blue", px);
}

static wchar_t system_drive = 0;

BareImage icons_for_drive(const wchar_t *root, int type, float px) {
    wchar_t n[ADDR_MAX];
    norm(root, n, countof(n));
    BareImage img = own_icon(n, px);
    if (img) return img;
    if (!system_drive) {
        wchar_t *pf = plat_known_folder(PLAT_FOLDER_PROGRAM_FILES, 0);
        system_drive = pf && pf[0] ? (wchar_t)towupper(pf[0]) : L'?';
        free(pf);
    }
    const char *name = "drive";
    switch (type) {
    case PLAT_DRIVE_REMOVABLE: name = "drive-usb"; break;
    case PLAT_DRIVE_REMOTE: name = "drive-network"; break;
    case PLAT_DRIVE_CDROM: name = "drive-optical"; break;
    default:
        if ((wchar_t)towupper(n[0]) == system_drive && (PLAT_ROOT_LEN > 1 || !n[1])) name = "drive-system";
        break;
    }
    return icons_window(name, px);
}

BareImage icons_for_location(const wchar_t *path, float px) {
    if (!path) return 0;
    if (rpath_is_remote(path)) return path_is_root(path) ? icons_window("network", px) : folder_picture("blue", px);
    if (!path_is_root(path)) return icons_for_folder(path, px);
    Drive drives[DRIVES_MAX];
    int n = shell_drives(drives, countof(drives));
    int type = PLAT_DRIVE_FIXED;
    for (int i = 0; i < n; i++)
        if (!plat_path_cmp(drives[i].root, path)) type = (int)drives[i].type;
    return icons_for_drive(path, type, px);
}

BareImage icons_for_pin(const wchar_t *path, const char *like, float px) {
    if (!path || !like || rpath_is_remote(path) || path_is_root(path)) return icons_for_location(path, px);
    wchar_t n[ADDR_MAX];
    norm(path, n, countof(n));
    BareImage img = own_icon(n, px);   /* an icon from the Change icon sheet wins */
    char spec[48];
    if (!img && !place_spec(n, spec, sizeof spec) && emblem_spec(like, spec, sizeof spec)) return folder_picture(spec, px);
    return icons_for_folder(path, px);
}

BareImage icons_for_entry(const Tab *t, const FsEntry *e, float px) {
    if (!fs_is_dir(e)) return 0;
    if (!t->arc && (tab_searching(t) || icons_dir_special(t->path))) {
        wchar_t p[ADDR_MAX];
        tab_entry_path(t, e, p, countof(p));
        return icons_for_folder(p, px);
    }
    return folder_picture("blue", px);
}
