/* vis_face.c: the built-in and the saved picture for the backgrounds of the Phonk style (vis_face.h). */
#include "vis_face.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "opts.h"
#include "plat_file.h"
#include "plat_proc.h"
#include "plat_quick.h"
#include "plat_text.h"

enum { PATH = 1024, MAX_FILE = 96 * 1024 * 1024 };

static struct {
    bool read;
    char path[VIS_PLACE_COUNT][PATH];    /* "": the built-in picture; NO_PICTURE: the drawing */
    char built[VIS_PLACE_COUNT][PATH];   /* "": the file is not there */
} F;

static const char *const KEY[VIS_PLACE_COUNT] = { "tall=", "wide=", "figure=", "skulls=", "pile=" };
static const wchar_t *const FILES[VIS_PLACE_COUNT] = { L"face.jpg", L"face.jpg", L"figure.jpg", L"skull-wall.jpg", L"skull-pile.jpg" };
static const char NO_PICTURE[] = "-";

/* CONQUEROR_VIS_PICTURES names a different folder (tools/test_player.py). */
static void find_built(void) {
    wchar_t dir[PLAT_PATH_MAX], file[PLAT_PATH_MAX];
    int n = plat_env_get(L"CONQUEROR_VIS_PICTURES", dir, PLAT_PATH_MAX);
    if (n <= 0 || n >= PLAT_PATH_MAX) {
        if (!plat_exe_path(file, PLAT_PATH_MAX)) return;
        wchar_t *slash = wcsrchr(file, PLAT_SEP);
        if (!slash) return;
        *slash = 0;
        n = _snwprintf(dir, PLAT_PATH_MAX, L"%ls" PLAT_SEPW L"visualizer", file);
        if (n < 0 || n >= PLAT_PATH_MAX) return;
    }
    for (int i = 0; i < VIS_PLACE_COUNT; i++) {
        n = _snwprintf(file, PLAT_PATH_MAX, L"%ls" PLAT_SEPW L"%ls", dir, FILES[i]);
        if (n < 0 || n >= PLAT_PATH_MAX || plat_attrs(file) == PLAT_ATTR_INVALID) continue;
        if (plat_utf16_to_utf8(file, -1, F.built[i], PATH) <= 0) F.built[i][0] = 0;
    }
}

static bool own(int i) { return F.path[i][0] && strcmp(F.path[i], NO_PICTURE); }

/* The user has a picture for this place. The face has two parts. */
static bool own_place(VisPlace place) { return own(place) || (place == VIS_PLACE_FACE && own(VIS_PLACE_FACE_WIDE)); }

static void load(void) {
    if (F.read) return;
    F.read = true;
    find_built();
    wchar_t file[PLAT_PATH_MAX];
    if (!opts_state_file(L"visualizer-face.txt", file)) return;
    FILE *f = _wfopen(file, L"rb");
    if (!f) return;
    char line[PATH + 16];
    while (fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = 0;
        for (int i = 0; i < VIS_PLACE_COUNT; i++) {
            size_t n = strlen(KEY[i]);
            if (!strncmp(line, KEY[i], n)) snprintf(F.path[i], PATH, "%s", line + n);
        }
    }
    fclose(f);
}

static bool save(void) {
    wchar_t file[PLAT_PATH_MAX];
    if (!opts_state_file(L"visualizer-face.txt", file)) return false;
    FILE *f = _wfopen(file, L"wb");
    if (!f) return false;
    bool ok = true;
    for (int i = 0; i < VIS_PLACE_COUNT; i++)
        if (F.path[i][0]) ok = fprintf(f, "%s%s\n", KEY[i], F.path[i]) > 0 && ok;
    return fclose(f) == 0 && ok;
}

/* The shape of a picture: 1 wide, 0 tall, -1 not a picture. The system reads what Bare cannot (WebP, HEIC). */
static int shape(const char *path) {
    wchar_t w[PLAT_PATH_MAX];
    if (plat_utf8_to_utf16(path, -1, w, PLAT_PATH_MAX) <= 0) return -1;
    FILE *f = _wfopen(w, L"rb");
    if (!f) return -1;
    int out = -1;
    long size = fseek(f, 0, SEEK_END) == 0 ? ftell(f) : 0;
    unsigned char *bytes = size > 0 && size <= MAX_FILE ? malloc((size_t)size) : NULL;
    if (bytes && fseek(f, 0, SEEK_SET) == 0 && fread(bytes, 1, (size_t)size, f) == (size_t)size) {
        int width = 0, height = 0;
        unsigned char *pixels = bare_image_decode(bytes, (int)size, &width, &height);
        if (pixels) out = width > height;
        bare_free(pixels);
        BareImage upright = out >= 0 ? bare_image_from_memory(bytes, (int)size) : 0;   /* a tall photo of a phone is stored on its side */
        if (upright) {
            BareVec2 d = bare_image_size(upright);
            out = d.x > d.y;
            bare_image_free(upright);
        }
    }
    free(bytes);
    fclose(f);
    int sw = 0, sh = 0;
    if (out < 0 && size > 0 && size <= MAX_FILE && plat_image_size(w, &sw, &sh) && sw > 0 && sh > 0) out = sw > sh;
    return out;
}

bool vis_face_choose(VisPlace place, const char *path) {
    load();
    if (place < 0 || !path || strlen(path) >= PATH) return false;
    int wide = shape(path);
    if (wide < 0) return false;
    if (place == VIS_PLACE_FACE && wide) place = VIS_PLACE_FACE_WIDE;
    char old[PATH];
    memcpy(old, F.path[place], PATH);
    snprintf(F.path[place], PATH, "%s", path);
    bool off = place == VIS_PLACE_FACE_WIDE && !strcmp(F.path[VIS_PLACE_FACE], NO_PICTURE);
    if (off) F.path[VIS_PLACE_FACE][0] = 0;
    if (save()) return true;
    memcpy(F.path[place], old, PATH);
    if (off) memcpy(F.path[VIS_PLACE_FACE], NO_PICTURE, sizeof NO_PICTURE);
    return false;
}

void vis_face_remove(VisPlace place) {
    load();
    if (place < 0) return;
    bool mine = own_place(place);
    F.path[place][0] = 0;
    if (place == VIS_PLACE_FACE) F.path[VIS_PLACE_FACE_WIDE][0] = 0;
    if (!mine) memcpy(F.path[place], NO_PICTURE, sizeof NO_PICTURE);
    save();
}

void vis_face_remove_one(VisPlace place) {
    load();
    if (place < 0 || !own(place)) return;
    F.path[place][0] = 0;
    save();
}

void vis_face_use_built(VisPlace place) {
    load();
    if (place < 0 || own_place(place)) return;
    F.path[place][0] = 0;
    save();
}

VisBuiltIn vis_face_built(VisPlace place) {
    load();
    if (place < 0 || !(F.built[place][0] || (place == VIS_PLACE_FACE && F.built[VIS_PLACE_FACE_WIDE][0]))) return VIS_BUILT_NONE;
    return strcmp(F.path[place], NO_PICTURE) ? VIS_BUILT_ON : VIS_BUILT_OFF;
}

const char *vis_face_name(VisPlace place) {
    load();
    if (place < 0 || !own(place)) return "";
    const char *p = F.path[place], *name = p;
    for (; *p; p++) if (*p == '/' || *p == (char)PLAT_SEP) name = p + 1;
    return name;
}

int vis_face_paths(VisPlace place, bool wide, const char *paths[4]) {
    load();
    int n = 0;
    if (place < 0) return 0;
    if (place > VIS_PLACE_FIGURE && wide) return 0;   /* the drawn wall is better at the sides */
    if (!strcmp(F.path[place], NO_PICTURE)) return 0;
    /* The pictures of the user come first. When their files are gone, the built-in ones show. */
    for (int built = own_place(place) ? 0 : 1; built < 2; built++) {
        int at = place == VIS_PLACE_FACE ? wide : (int)place;
        for (int i = 0; i < (place == VIS_PLACE_FACE ? 2 : 1); i++, at = !at) {
            const char *path = built ? F.built[at] : own(at) ? F.path[at] : "";
            if (path[0]) paths[n++] = path;
        }
    }
    return n;
}

BareImage vis_face_picture(VisPlace place, float width, float height, bool *wait) {
    const char *paths[4];
    int n = vis_face_paths(place, width > height, paths);
    *wait = false;
    for (int i = 0; i < n; i++) {
        BareImage image = vis_face_load(paths[i], height, wait);
        if (image || *wait) return image;
    }
    return 0;
}
