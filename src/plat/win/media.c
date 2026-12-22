/* media.c: media properties through the Shell property system (plat_media.h). */
#define COBJMACROS
#include "win.h"

#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <math.h>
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


/* ---- the loudness of a sound file ---- */

typedef HRESULT (WINAPI *StartupFn)(ULONG, DWORD);
typedef HRESULT (WINAPI *ShutdownFn)(void);
typedef HRESULT (WINAPI *TypeFn)(IMFMediaType **);
typedef HRESULT (WINAPI *ReaderFn)(LPCWSTR, IMFAttributes *, IMFSourceReader **);

static const GUID mt_major = { 0x48EBA18E, 0xF8C9, 0x4687, { 0xBF, 0x11, 0x0A, 0x74, 0xC9, 0xF9, 0x6A, 0x8F } };
static const GUID mt_sub = { 0xF7E34C9A, 0x42E8, 0x4714, { 0xB7, 0x4B, 0xCB, 0x29, 0xD7, 0x2C, 0x35, 0xE5 } };
static const GUID mt_audio = { 0x73647561, 0x0000, 0x0010, { 0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71 } };
static const GUID mt_float = { 0x00000003, 0x0000, 0x0010, { 0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71 } };
static const GUID pd_duration = { 0x6C990D33, 0xBB8E, 0x477A, { 0x85, 0x98, 0x0D, 0x5D, 0x96, 0xFC, 0xD8, 0x8A } };

bool plat_media_loudness(const PlatChar *path, uint8_t *out, int n) {
    /* loaded on the first use, so a start of the program does not load Media Foundation */
    HMODULE plat = LoadLibraryExW(L"mfplat.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
    HMODULE rw = LoadLibraryExW(L"mfreadwrite.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
    StartupFn startup = plat ? (StartupFn)(void *)GetProcAddress(plat, "MFStartup") : NULL;
    ShutdownFn shutdown = plat ? (ShutdownFn)(void *)GetProcAddress(plat, "MFShutdown") : NULL;
    TypeFn new_type = plat ? (TypeFn)(void *)GetProcAddress(plat, "MFCreateMediaType") : NULL;
    ReaderFn new_reader = rw ? (ReaderFn)(void *)GetProcAddress(rw, "MFCreateSourceReaderFromURL") : NULL;
    if (!startup || !shutdown || !new_type || !new_reader || FAILED(startup(MF_VERSION, MFSTARTUP_LITE))) return false;
    IMFSourceReader *r = NULL;
    IMFMediaType *type = NULL;
    double level[256] = { 0 }, top = 0;
    LONGLONG length = 0;
    bool ok = n > 0 && n <= 256 && SUCCEEDED(new_reader(path, NULL, &r)) && SUCCEEDED(new_type(&type));
    if (ok) {
        IMFSourceReader_SetStreamSelection(r, (DWORD)MF_SOURCE_READER_ALL_STREAMS, FALSE);
        IMFSourceReader_SetStreamSelection(r, (DWORD)MF_SOURCE_READER_FIRST_AUDIO_STREAM, TRUE);
        IMFMediaType_SetGUID(type, &mt_major, &mt_audio);
        IMFMediaType_SetGUID(type, &mt_sub, &mt_float);
        PROPVARIANT v;
        PropVariantInit(&v);
        ok = SUCCEEDED(IMFSourceReader_SetCurrentMediaType(r, (DWORD)MF_SOURCE_READER_FIRST_AUDIO_STREAM, NULL, type)) &&
             SUCCEEDED(IMFSourceReader_GetPresentationAttribute(r, (DWORD)MF_SOURCE_READER_MEDIASOURCE, &pd_duration, &v)) && v.vt == VT_UI8;
        if (ok) length = (LONGLONG)v.uhVal.QuadPart;
        PropVariantClear(&v);
    }
    for (int i = 0; ok && i < n; i++) {
        PROPVARIANT at;
        PropVariantInit(&at);
        at.vt = VT_I8;
        at.hVal.QuadPart = length / n * i;
        IMFSourceReader_SetCurrentPosition(r, &GUID_NULL, &at);
        double sum = 0;
        uint64_t count = 0;
        for (int k = 0; k < 6 && count < 8000; k++) {   /* about 0.1 s */
            DWORD flags = 0;
            IMFSample *s = NULL;
            IMFMediaBuffer *b = NULL;
            if (FAILED(IMFSourceReader_ReadSample(r, (DWORD)MF_SOURCE_READER_FIRST_AUDIO_STREAM, 0, NULL, &flags, NULL, &s))) { ok = i > 0; break; }
            BYTE *data;
            DWORD bytes = 0;
            if (s && SUCCEEDED(IMFSample_ConvertToContiguousBuffer(s, &b)) && SUCCEEDED(IMFMediaBuffer_Lock(b, &data, NULL, &bytes))) {
                const float *f = (const float *)data;
                for (DWORD j = 0; j < bytes / 4; j++) if (f[j] == f[j]) sum += (double)f[j] * f[j];
                count += bytes / 4;
                IMFMediaBuffer_Unlock(b);
            }
            if (b) IMFMediaBuffer_Release(b);
            if (s) IMFSample_Release(s);
            if (flags & (MF_SOURCE_READERF_ENDOFSTREAM | MF_SOURCE_READERF_ERROR)) break;
        }
        level[i] = count ? sqrt(sum / (double)count) : 0;
        if (level[i] > top) top = level[i];
    }
    if (type) IMFMediaType_Release(type);
    if (r) IMFSourceReader_Release(r);
    shutdown();
    if (!ok) return false;
    for (int i = 0; i < n; i++) out[i] = top > 0 ? (uint8_t)(100 * level[i] / top + 0.5) : 0;   /* silence is a flat line */
    return true;
}
