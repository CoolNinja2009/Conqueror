/* photo.c: the rating, the size and the date of a photo (plat_photo_read in plat_media.h), from the EXIF values that
 * quick.c reads and from the image size. A video or a song has none of the values here: ffprobe would start one process
 * for each file of a folder. */
#include "linux.h"

#include "../plat_media.h"
#include "../plat_quick.h"
#include "../plat_time.h"

bool plat_photo_read(const PlatChar *path, bool picture, bool fast_only, PlatPhoto *out) {
    memset(out, 0, sizeof *out);
    if (!picture) return true;
    if (fast_only) return false;
    bool ok = plat_image_size(path, &out->w, &out->h);
    PlatProps *p = plat_props_open(path, false);
    if (!p) return ok;
    char v[64];
    if (plat_props_get(p, "System.Rating", v, sizeof v)) out->rating = atoi(v);
    if (plat_props_get(p, "System.Photo.DateTaken", v, sizeof v)) {
        PlatDate d = { 0 };
        if (sscanf(v, "%d-%d-%d %d:%d:%d", &d.year, &d.month, &d.day, &d.hour, &d.minute, &d.second) >= 3)
            plat_time_from_local(&d, &out->taken);
    }
    plat_props_close(p);
    return true;
}
