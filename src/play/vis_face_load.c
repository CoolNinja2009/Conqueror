/* vis_face_load.c: loads the picture of a face at a height that fits the window (vis_face.h). */
#include "vis_face.h"

BareImage vis_face_load(const char *path, float height, bool *wait) {
    /* A few fixed heights, so a drag of the window edge does not read the file for each size. The height is not much more
     * than that of the window, because the picture has no smaller copies for the shader. */
    static const int STEP[] = { 720, 1080, 1440, 2160 };
    static int shown;
    int want = 0;
    while (want < 3 && (float)STEP[want] < height) want++;
    BarePictureOptions o = { .height = STEP[want], .still = true };
    BareImage image = bare_picture_(path, o);
    *wait = false;
    if (image) { shown = STEP[want]; return image; }
    if (bare_picture_failed(path, o)) return 0;
    *wait = true;
    if (shown && shown != STEP[want]) {   /* the last size stays until the new one is ready */
        image = bare_picture(path, .height = shown, .still = true);
        if (image) *wait = false;
    }
    return image;
}
