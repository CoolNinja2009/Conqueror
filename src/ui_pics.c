/* ui_pics.c: the picture of any file (ui_pics.h). Bare reads the usual formats. posters.c makes the others, and is also the second try
 * for a usual format that the system cannot read (for example AVIF without its codec). The thumbnail of the system is the last try. */
#include <math.h>
#include <string.h>

#include "pics.h"
#include "posters.h"
#include "ui_pics.h"
#include "watch.h"
#include "plat/plat.h"

#define CLOUD (PLAT_ATTR_OFFLINE | PLAT_ATTR_RECALL_ON_OPEN | PLAT_ATTR_RECALL_ON_DATA_ACCESS)
#define GONE 1024
static uint64_t gone[GONE];                          /* files without a picture: Bare would try them again each 5 seconds */

static uint64_t key_of(const wchar_t *path, uint64_t size, uint64_t mtime) {
    uint64_t h = 0xCBF29CE484222325ull;
    for (; *path; path++) h = (h ^ (uint32_t)*path) * 0x100000001B3ull;
    h = (h ^ size) * 0x100000001B3ull;
    h = (h ^ mtime) * 0x100000001B3ull;
    return h ? h : 1;
}

static bool video_ext(const char *ext) { return watch_is_video(ext, (int)strlen(ext)); }

bool ui_pic_class_shows(const char *ext) {
    PicClass c = pics_class(ext);
    return (c != PIC_NONE && c != PIC_DOC) || video_ext(ext);
}

bool ui_pic_gone(const wchar_t *path, uint64_t size, uint64_t mtime) {
    uint64_t key = key_of(path, size, mtime);
    return gone[key % GONE] == key;
}

UiPic ui_file_picture(const wchar_t *path, uint64_t size, uint64_t mtime, uint32_t attrs, int width, int height, BareImage *img) {
    char p[ADDR_MAX * 3], ext[16];
    *img = 0;
    pics_ext(path, ext, sizeof ext);
    PicClass c = pics_class(ext);
    bool cloud = (attrs & CLOUD) != 0, video = video_ext(ext);
    if (c == PIC_NONE && !video) return UI_PIC_NONE;
    if (ui_pic_gone(path, size, mtime)) return UI_PIC_NONE;
    u8_from_w(p, sizeof p, path, -1);
    BarePictureOptions options = { .width = width, .height = height, .still = true, .cached_only = cloud };
    if (cloud || c == PIC_PLAIN || video) {
        *img = bare_picture_(p, options);
        if (*img) return UI_PIC_READY;
        if (!bare_picture_failed(p, options)) return UI_PIC_WAIT;
        if (cloud) return UI_PIC_NONE;
    }
    wchar_t made[2048];
    PosterState st = posters_get(path, size, mtime, attrs, made, countof(made));
    if (st == POSTER_WAIT) return UI_PIC_WAIT;
    if (st == POSTER_READY) {
        char m[3 * countof(made)];
        u8_from_w(m, sizeof m, made, -1);
        options.still = true;
        *img = bare_picture_(m, options);
        if (*img) return UI_PIC_READY;
        if (!bare_picture_failed(m, options)) return UI_PIC_WAIT;
    }
    if (c != PIC_PLAIN && !video) {                  /* a program on this computer can have a thumbnail for its own files */
        options.poster = true;
        *img = bare_picture_(p, options);
        if (*img) return UI_PIC_READY;
        if (!bare_picture_failed(p, options)) return UI_PIC_WAIT;
    }
    uint64_t key = key_of(path, size, mtime);
    gone[key % GONE] = key;
    return UI_PIC_NONE;
}

UiPic ui_copy_picture(const wchar_t *copy, int width, int height, BareImage *img) {
    PlatStat st;
    *img = 0;
    if (!copy || !plat_stat(copy, &st)) return UI_PIC_NONE;
    return ui_file_picture(copy, st.size, st.written, st.attrs, width, height, img);
}

void ui_pic_whole(BareImage img, float w, float h, const char *ext, float radius) {
    BareVec2 d = bare_image_size(img);
    if (d.x < 1 || d.y < 1) return;
    float k = fminf(w / d.x, h / d.y);
    bare_stack(.width = d.x * k, .height = d.y * k, .radius = radius, .color = pics_wants_paper(ext) ? BARE_RGB(226, 228, 232) : BARE_CLEAR,
               .shadow = { 0, 4, 12, 0, BARE_RGBA(0, 0, 0, L.sheet ? 0 : 60) }) {
        bare_box(.width = d.x * k, .height = d.y * k, .radius = radius, .image = img);
    }
}
