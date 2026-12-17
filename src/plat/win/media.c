/* media.c: media properties through the Shell property system (plat_media.h). */
#define COBJMACROS
#include "win.h"

#include <propidl.h>
#include <propsys.h>
#include <shlobj.h>
#include <shobjidl.h>

#include "../plat_media.h"

/* System.Media.Duration: {64440490-4C8B-11D1-8B70-080036B11A03}, 3; 100 ns units */
static const PROPERTYKEY key_duration = { { 0x64440490, 0x4C8B, 0x11D1, { 0x8B, 0x70, 0x08, 0x00, 0x36, 0xB1, 0x1A, 0x03 } }, 3 };

int64_t plat_media_duration_ms(const PlatChar *path, bool fast_only) {
    IPropertyStore *ps = NULL;
    int64_t ms = -1;
    /* GPS_DEFAULT opens the file through its property handler but never a slow (offline) one; fast properties
     * only come from what the system holds without opening it */
    GETPROPERTYSTOREFLAGS f = fast_only ? GPS_FASTPROPERTIESONLY : GPS_DEFAULT;
    if (SUCCEEDED(SHGetPropertyStoreFromParsingName(path, NULL, f, &IID_IPropertyStore, (void **)&ps))) {
        PROPVARIANT v;
        PropVariantInit(&v);
        if (SUCCEEDED(IPropertyStore_GetValue(ps, &key_duration, &v)) && v.vt == VT_UI8 && v.uhVal.QuadPart > 0)
            ms = (int64_t)(v.uhVal.QuadPart / 10000);
        PropVariantClear(&v);
        IPropertyStore_Release(ps);
    }
    return ms;
}

