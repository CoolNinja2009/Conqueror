/* photo.c: the rating, the size and the date of a photo or a video, from the property store of the file and from the
 * image codecs (plat_photo_read in plat_media.h). */
#define COBJMACROS
#include "win.h"

#include <initguid.h>
#include <propkey.h>
#include <propsys.h>
#include <propvarutil.h>
#include <shlobj.h>
#include <shobjidl.h>

#include "../plat_media.h"
#include "../plat_quick.h"

#define FT_1990 122756256000000000ull   /* 1990-01-01 as a file time */

static uint32_t number(IPropertyStore *ps, REFPROPERTYKEY key) {
    PROPVARIANT v;
    PropVariantInit(&v);
    ULONG n = 0;
    if (FAILED(IPropertyStore_GetValue(ps, key, &v)) || v.vt == VT_EMPTY || FAILED(PropVariantToUInt32(&v, &n))) n = 0;
    PropVariantClear(&v);
    return n;
}

static uint64_t date(IPropertyStore *ps, REFPROPERTYKEY key) {
    PROPVARIANT v;
    PropVariantInit(&v);
    uint64_t t = 0;
    if (SUCCEEDED(IPropertyStore_GetValue(ps, key, &v)) && v.vt == VT_FILETIME)
        t = (uint64_t)v.filetime.dwHighDateTime << 32 | v.filetime.dwLowDateTime;
    PropVariantClear(&v);
    return t;
}

bool plat_photo_read(const PlatChar *path, bool picture, bool fast_only, PlatPhoto *out) {
    memset(out, 0, sizeof *out);
    IPropertyStore *ps = NULL;
    GETPROPERTYSTOREFLAGS f = fast_only ? GPS_FASTPROPERTIESONLY : GPS_DEFAULT;
    bool ok = SUCCEEDED(SHGetPropertyStoreFromParsingName(path, NULL, f, &IID_IPropertyStore, (void **)&ps));
    if (ok) {
        uint32_t rating = number(ps, &PKEY_Rating), w = number(ps, &PKEY_Image_HorizontalSize), h = number(ps, &PKEY_Image_VerticalSize);
        bool turned = false;
        if (picture) {   /* on its side (EXIF 5 to 8): Windows turns the size for a JPEG, but not for a TIFF or a DNG */
            uint32_t o = number(ps, &PKEY_Photo_Orientation);
            int tw, th;
            if (o >= 5 && o <= 8 && !fast_only && plat_image_size(path, &tw, &th)) w = (uint32_t)tw, h = (uint32_t)th;
        } else if (!w && !h) {
            w = number(ps, &PKEY_Video_FrameWidth);
            h = number(ps, &PKEY_Video_FrameHeight);
            uint32_t o = number(ps, &PKEY_Video_Orientation);   /* degrees */
            turned = o == 90 || o == 270;
        }
        if (rating <= 99) out->rating = (int)rating;
        if (w && h && w < 1u << 24 && h < 1u << 24) {
            out->w = (int)(turned ? h : w);
            out->h = (int)(turned ? w : h);
        }
        out->taken = date(ps, &PKEY_Photo_DateTaken);
        if (!out->taken && !picture) {   /* a camera with no clock writes 1904 or 1970 */
            out->taken = date(ps, &PKEY_Media_DateEncoded);
            if (out->taken < FT_1990) out->taken = 0;
        }
        IPropertyStore_Release(ps);
    }
    if (picture && !fast_only && !out->w && plat_image_size(path, &out->w, &out->h)) ok = true;
    return ok;
}
