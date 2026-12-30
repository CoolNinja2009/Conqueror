/* vis_face.c: the saved picture for the backgrounds of the Phonk style (vis_face.h). */
#include "vis_face.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "opts.h"
#include "plat_file.h"
#include "plat_text.h"

enum { PATH = 1024, MAX_FILE = 96 * 1024 * 1024 };

static struct {
    bool read;
    char path[VIS_PLACE_COUNT][PATH];
} F;

static const char *const KEY[VIS_PLACE_COUNT] = { "tall=", "wide=", "figure=", "skulls=", "pile=" };

static void load(void) {
    if (F.read) return;
    F.read = true;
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

/* The shape of a picture: 1 wide, 0 tall, -1 not a picture that Bare reads by itself. */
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
    }
    free(bytes);
    fclose(f);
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
    if (save()) return true;
    memcpy(F.path[place], old, PATH);
    return false;
}

void vis_face_remove(VisPlace place) {
    load();
    if (place < 0) return;
    F.path[place][0] = 0;
    if (place == VIS_PLACE_FACE) F.path[VIS_PLACE_FACE_WIDE][0] = 0;
    save();
}

const char *vis_face_name(VisPlace place) {
    load();
    if (place < 0) return "";
    const char *p = F.path[place], *name = p;
    for (; *p; p++) if (*p == '/' || *p == (char)PLAT_SEP) name = p + 1;
    return name;
}

BareImage vis_face_picture(VisPlace place, float width, float height, bool *wait) {
    load();
    *wait = false;
    if (place < 0) return 0;
    if (place > VIS_PLACE_FIGURE && width > height) return 0;   /* the drawn wall is better at the sides */
    if (place > VIS_PLACE_FACE_WIDE) return F.path[place][0] ? vis_face_load(F.path[place], height, wait) : 0;
    int at = width > height;
    for (int i = 0; i < 2; i++, at = !at) {
        if (!F.path[at][0]) continue;
        BareImage image = vis_face_load(F.path[at], height, wait);
        if (image || *wait) return image;
    }
    return 0;
}
