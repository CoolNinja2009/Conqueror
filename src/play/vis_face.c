/* vis_face.c: the saved picture for the face presets (vis_face.h). */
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
    char path[2][PATH];   /* 0: tall, 1: wide */
} F;

static const char *const KEY[2] = { "tall=", "wide=" };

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
        for (int i = 0; i < 2; i++)
            if (!strncmp(line, KEY[i], 5)) snprintf(F.path[i], PATH, "%s", line + 5);
    }
    fclose(f);
}

static bool save(void) {
    wchar_t file[PLAT_PATH_MAX];
    if (!opts_state_file(L"visualizer-face.txt", file)) return false;
    FILE *f = _wfopen(file, L"wb");
    if (!f) return false;
    bool ok = true;
    for (int i = 0; i < 2; i++)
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

bool vis_face_choose(const char *path) {
    load();
    if (!path || strlen(path) >= PATH) return false;
    int place = shape(path);
    if (place < 0) return false;
    char old[PATH];
    memcpy(old, F.path[place], PATH);
    snprintf(F.path[place], PATH, "%s", path);
    if (save()) return true;
    memcpy(F.path[place], old, PATH);
    return false;
}

void vis_face_remove(void) {
    load();
    F.path[0][0] = F.path[1][0] = 0;
    save();
}

const char *vis_face_name(bool wide) {
    load();
    const char *p = F.path[wide], *name = p;
    for (; *p; p++) if (*p == '/' || *p == (char)PLAT_SEP) name = p + 1;
    return name;
}

BareImage vis_face_picture(float width, float height, bool *wait) {
    load();
    *wait = false;
    int place = width > height;
    for (int i = 0; i < 2; i++, place = !place) {
        if (!F.path[place][0]) continue;
        BareImage image = vis_face_load(F.path[place], height, wait);
        if (image || *wait) return image;
    }
    return 0;
}
