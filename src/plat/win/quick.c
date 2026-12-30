/* quick.c: preview handlers, the sound player, the property store and the image codecs (plat_quick.h).
 *
 * The preview handler draws in a popup window that the main window owns, not in a child window: Bare's window
 * shows its frames through a swap chain, and the system draws that above the child windows of the window. The
 * popup has no frame, never becomes the active window, and follows the place that plat_qprev_place gives it. */
#define COBJMACROS
#include "win.h"

#include <mfplay.h>
#include <propkey.h>
#include <propsys.h>
#include <propvarutil.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <shobjidl.h>
#include <wincodec.h>
#include <wincodecsdk.h>

#include <stdio.h>
#include <string.h>

#include "../plat_quick.h"

/* ---- the main window ------------------------------------------------------------------------------------------ */

static BOOL CALLBACK find_main(HWND w, LPARAM out) {
    if (!IsWindowVisible(w) || GetWindow(w, GW_OWNER)) return TRUE;
    *(HWND *)out = w;
    return FALSE;
}

static HWND main_window(void) {
    HWND w = NULL;
    EnumThreadWindows(GetCurrentThreadId(), find_main, (LPARAM)&w);
    return w;
}

static bool to_utf8(const wchar_t *w, char *out, int cap) {
    if (!out || cap < 1) return false;
    out[0] = 0;
    if (!w) return true;
    if (WideCharToMultiByte(CP_UTF8, 0, w, -1, out, cap, NULL, NULL) > 0) return true;
    out[0] = 0;
    /* too long: the start of the text, cut between two characters */
    int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, NULL, 0, NULL, NULL);
    char *all = n > cap ? (char *)malloc((size_t)n) : NULL;
    if (all && WideCharToMultiByte(CP_UTF8, 0, w, -1, all, n, NULL, NULL) > 0) {
        int k = cap - 1;
        while (k > 0 && ((unsigned char)all[k] & 0xC0) == 0x80) k--;
        memcpy(out, all, (size_t)k);
        out[k] = 0;
    }
    free(all);
    return false;
}

static wchar_t *to_wide(const char *s) {
    if (!s) s = "";
    int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, NULL, 0);
    if (n <= 0) return NULL;
    wchar_t *w = (wchar_t *)malloc((size_t)n * sizeof *w);
    if (w) MultiByteToWideChar(CP_UTF8, 0, s, -1, w, n);
    return w;
}

/* ---- preview handlers ------------------------------------------------------------------------------------------ */

#define PREVIEW_HANDLER_SHELLEX L"{8895b1c6-b41f-4c1c-a562-0d564250836f}"

static HWND host;                   /* the popup that holds the preview */
static IPreviewHandler *handler;
static volatile LONG escape_seen;
static HACCEL accel;                /* Esc: the handler gives it to the frame */

/* The frame of the handler (IPreviewHandlerFrame): it gives Esc back to Conqueror. One static object. */
static HRESULT STDMETHODCALLTYPE fr_query(IPreviewHandlerFrame *self, REFIID riid, void **out) {
    if (IsEqualIID(riid, &IID_IUnknown) || IsEqualIID(riid, &IID_IPreviewHandlerFrame)) {
        *out = self;
        return S_OK;
    }
    *out = NULL;
    return E_NOINTERFACE;
}
static ULONG STDMETHODCALLTYPE fr_ref(IPreviewHandlerFrame *self) { (void)self; return 1; }
static HRESULT STDMETHODCALLTYPE fr_context(IPreviewHandlerFrame *self, PREVIEWHANDLERFRAMEINFO *info) {
    (void)self;
    if (!info) return E_POINTER;
    if (!accel) {
        ACCEL a = { FVIRTKEY, VK_ESCAPE, 1 };
        accel = CreateAcceleratorTableW(&a, 1);
    }
    info->haccel = accel;
    info->cAccelEntries = accel ? 1 : 0;
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE fr_accel(IPreviewHandlerFrame *self, MSG *m) {
    (void)self;
    if (m && (m->message == WM_KEYDOWN || m->message == WM_SYSKEYDOWN) && m->wParam == VK_ESCAPE) {
        InterlockedExchange(&escape_seen, 1);
        HWND w = main_window();
        if (w) SetForegroundWindow(w);
        return S_OK;
    }
    return S_FALSE;
}
static IPreviewHandlerFrameVtbl frame_vtbl = { fr_query, fr_ref, fr_ref, fr_context, fr_accel };
static IPreviewHandlerFrame frame = { &frame_vtbl };

static LRESULT CALLBACK host_proc(HWND w, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_MOUSEACTIVATE) return MA_NOACTIVATE;
    if (msg == WM_ERASEBKGND) {
        RECT r;
        GetClientRect(w, &r);
        FillRect((HDC)wp, &r, (HBRUSH)GetStockObject(WHITE_BRUSH));
        return 1;
    }
    return DefWindowProcW(w, msg, wp, lp);
}

static bool host_make(HWND owner) {
    static bool registered;
    HINSTANCE inst = GetModuleHandleW(NULL);
    if (!registered) {
        WNDCLASSEXW wc = { .cbSize = sizeof wc, .lpfnWndProc = host_proc, .hInstance = inst,
                           .hCursor = LoadCursorW(NULL, (LPCWSTR)IDC_ARROW), .lpszClassName = L"ConquerorQuickLook" };
        if (!RegisterClassExW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return false;
        registered = true;
    }
    if (!host)
        host = CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW, L"ConquerorQuickLook", L"", WS_POPUP | WS_CLIPCHILDREN,
                               0, 0, 1, 1, owner, NULL, inst, NULL);
    return host != NULL;
}

static void host_place(int x, int y, int w, int h, bool shown) {
    HWND owner = main_window();
    if (!host || !owner) return;
    POINT p = { x, y };
    ClientToScreen(owner, &p);
    if (w < 1) w = 1;
    if (h < 1) h = 1;
    SetWindowPos(host, NULL, p.x, p.y, w, h,
                 SWP_NOACTIVATE | SWP_NOZORDER | SWP_NOOWNERZORDER | (shown ? SWP_SHOWWINDOW : SWP_HIDEWINDOW));
    if (handler) {
        RECT r = { 0, 0, w, h };
        IPreviewHandler_SetRect(handler, &r);
    }
}

static bool handler_clsid(const wchar_t *path, CLSID *out) {
    const wchar_t *dot = wcsrchr(path, L'.');
    const wchar_t *slash = wcsrchr(path, L'\\');
    if (!dot || (slash && dot < slash)) return false;
    wchar_t s[64];
    DWORD n = 64;
    if (FAILED(AssocQueryStringW(ASSOCF_INIT_DEFAULTTOSTAR, ASSOCSTR_SHELLEXTENSION, dot, PREVIEW_HANDLER_SHELLEX, s, &n)))
        return false;
    return SUCCEEDED(CLSIDFromString(s, out));
}

bool plat_qprev_available(const PlatChar *path) {
    CLSID c;
    return path && handler_clsid(path, &c);
}

/* Gives the file to the handler in the first way it takes: a stream, a path or a shell item. */
static bool handler_init(IPreviewHandler *h, const wchar_t *path) {
    IInitializeWithStream *is = NULL;
    if (SUCCEEDED(IPreviewHandler_QueryInterface(h, &IID_IInitializeWithStream, (void **)&is))) {
        IStream *st = NULL;
        HRESULT r = SHCreateStreamOnFileEx(path, STGM_READ | STGM_SHARE_DENY_NONE, 0, FALSE, NULL, &st);
        if (SUCCEEDED(r)) r = IInitializeWithStream_Initialize(is, st, STGM_READ);
        if (st) IStream_Release(st);
        IInitializeWithStream_Release(is);
        if (SUCCEEDED(r)) return true;
    }
    IInitializeWithFile *f = NULL;
    if (SUCCEEDED(IPreviewHandler_QueryInterface(h, &IID_IInitializeWithFile, (void **)&f))) {
        HRESULT r = IInitializeWithFile_Initialize(f, path, STGM_READ);
        IInitializeWithFile_Release(f);
        if (SUCCEEDED(r)) return true;
    }
    IInitializeWithItem *it = NULL;
    if (SUCCEEDED(IPreviewHandler_QueryInterface(h, &IID_IInitializeWithItem, (void **)&it))) {
        IShellItem *si = NULL;
        HRESULT r = SHCreateItemFromParsingName(path, NULL, &IID_IShellItem, (void **)&si);
        if (SUCCEEDED(r)) r = IInitializeWithItem_Initialize(it, si, STGM_READ);
        if (si) IShellItem_Release(si);
        IInitializeWithItem_Release(it);
        if (SUCCEEDED(r)) return true;
    }
    return false;
}

void plat_qprev_close(void) {
    if (handler) {
        IPreviewHandler_Unload(handler);
        IObjectWithSite *site = NULL;
        if (SUCCEEDED(IPreviewHandler_QueryInterface(handler, &IID_IObjectWithSite, (void **)&site))) {
            IObjectWithSite_SetSite(site, NULL);
            IObjectWithSite_Release(site);
        }
        IPreviewHandler_Release(handler);
        handler = NULL;
    }
    if (host) {
        DestroyWindow(host);
        host = NULL;
    }
    InterlockedExchange(&escape_seen, 0);
}

bool plat_qprev_open(const PlatChar *path, int x, int y, int w, int h) {
    plat_qprev_close();
    CLSID c;
    HWND owner = main_window();
    if (!path || !owner || !handler_clsid(path, &c)) return false;
    /* most handlers run in the surrogate process of the system (prevhost.exe); some only in this process */
    IPreviewHandler *ph = NULL;
    if (FAILED(CoCreateInstance(&c, NULL, CLSCTX_LOCAL_SERVER, &IID_IPreviewHandler, (void **)&ph)) &&
        FAILED(CoCreateInstance(&c, NULL, CLSCTX_INPROC_SERVER, &IID_IPreviewHandler, (void **)&ph)))
        return false;
    if (!handler_init(ph, path) || !host_make(owner)) {
        IPreviewHandler_Release(ph);
        return false;
    }
    IObjectWithSite *site = NULL;
    if (SUCCEEDED(IPreviewHandler_QueryInterface(ph, &IID_IObjectWithSite, (void **)&site))) {
        IObjectWithSite_SetSite(site, (IUnknown *)&frame);
        IObjectWithSite_Release(site);
    }
    handler = ph;
    host_place(x, y, w, h, true);
    RECT r = { 0, 0, w < 1 ? 1 : w, h < 1 ? 1 : h };
    HRESULT hr = IPreviewHandler_SetWindow(ph, host, &r);
    if (SUCCEEDED(hr)) hr = IPreviewHandler_DoPreview(ph);
    if (FAILED(hr)) {
        plat_qprev_close();
        return false;
    }
    /* the main window keeps the keyboard: Space, Esc and the arrows are Quick look's */
    SetForegroundWindow(owner);
    SetFocus(owner);
    return true;
}

void plat_qprev_place(int x, int y, int w, int h, bool shown) { host_place(x, y, w, h, shown); }

bool plat_qprev_escape(void) { return InterlockedExchange(&escape_seen, 0) != 0; }

/* ---- the sound player ------------------------------------------------------------------------------------------ */

typedef HRESULT(WINAPI *MfpCreate)(LPCWSTR url, BOOL start, MFP_CREATION_OPTIONS opts, IMFPMediaPlayerCallback *cb,
                                   HWND wnd, IMFPMediaPlayer **out);
static IMFPMediaPlayer *player;
static const GUID pos_100ns = { 0 };   /* MFP_POSITIONTYPE_100NS (GUID_NULL), without mfuuid.lib */
static bool player_failed;

static MfpCreate mfp_create(void) {
    static MfpCreate fn;
    static bool tried;
    if (!tried) {
        tried = true;
        HMODULE m = LoadLibraryExW(L"mfplay.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (m) fn = (MfpCreate)(void *)GetProcAddress(m, "MFPCreateMediaPlayer");
    }
    return fn;
}

void plat_audio_close(void) {
    if (player) {
        IMFPMediaPlayer_Stop(player);
        IMFPMediaPlayer_Shutdown(player);
        IMFPMediaPlayer_Release(player);
        player = NULL;
    }
    player_failed = false;
}

bool plat_audio_open(const PlatChar *path, bool play) {
    plat_audio_close();
    MfpCreate create = mfp_create();
    if (!create || !path) return false;
    HRESULT hr = create(path, play ? TRUE : FALSE, 0, NULL, NULL, &player);
    if (FAILED(hr)) {
        player = NULL;
        player_failed = true;
        return false;
    }
    return true;
}

static int64_t position(const GUID *what, bool duration) {
    if (!player) return -1;
    PROPVARIANT v;
    PropVariantInit(&v);
    HRESULT hr = duration ? IMFPMediaPlayer_GetDuration(player, what, &v) : IMFPMediaPlayer_GetPosition(player, what, &v);
    int64_t ms = -1;   /* the length comes as VT_UI8, the position as VT_I8 */
    if (SUCCEEDED(hr) && v.vt == VT_I8) ms = v.hVal.QuadPart / 10000;
    else if (SUCCEEDED(hr) && v.vt == VT_UI8) ms = (int64_t)(v.uhVal.QuadPart / 10000);
    PropVariantClear(&v);
    return ms;
}

PlatAudioState plat_audio_state(void) {
    PlatAudioState s = { 0 };
    s.failed = player_failed;
    if (!player) return s;
    MFP_MEDIAPLAYER_STATE st = MFP_MEDIAPLAYER_STATE_EMPTY;
    IMFPMediaPlayer_GetState(player, &st);
    s.playing = st == MFP_MEDIAPLAYER_STATE_PLAYING;
    s.len_ms = position(&pos_100ns, true);
    s.pos_ms = position(&pos_100ns, false);
    s.loaded = s.len_ms > 0;
    if (s.pos_ms < 0) s.pos_ms = 0;
    if (s.len_ms < 0) s.len_ms = 0;
    if (st == MFP_MEDIAPLAYER_STATE_STOPPED) s.pos_ms = 0;
    return s;
}

void plat_audio_play(bool play) {
    if (!player) return;
    if (play) IMFPMediaPlayer_Play(player);
    else IMFPMediaPlayer_Pause(player);
}

void plat_audio_seek(int64_t ms) {
    if (!player) return;
    PROPVARIANT v;
    PropVariantInit(&v);
    v.vt = VT_I8;
    v.hVal.QuadPart = (ms < 0 ? 0 : ms) * 10000;
    IMFPMediaPlayer_SetPosition(player, &pos_100ns, &v);
}

/* ---- the property store ------------------------------------------------------------------------------------------ */

struct PlatProps {
    IPropertyStore *store;
    IPropertyStoreCapabilities *caps;
};

PlatProps *plat_props_open(const PlatChar *path, bool write) {
    IPropertyStore *ps = NULL;
    if (!path || FAILED(SHGetPropertyStoreFromParsingName(path, NULL, write ? GPS_READWRITE : GPS_DEFAULT,
                                                          &IID_IPropertyStore, (void **)&ps)))
        return NULL;
    PlatProps *p = (PlatProps *)calloc(1, sizeof *p);
    if (!p) { IPropertyStore_Release(ps); return NULL; }
    p->store = ps;
    if (write) IPropertyStore_QueryInterface(ps, &IID_IPropertyStoreCapabilities, (void **)&p->caps);
    return p;
}

void plat_props_close(PlatProps *p) {
    if (!p) return;
    if (p->caps) IPropertyStoreCapabilities_Release(p->caps);
    IPropertyStore_Release(p->store);
    free(p);
}

static bool key_of(const char *name, PROPERTYKEY *k, VARTYPE *vt) {
    wchar_t w[128];
    if (!name || !MultiByteToWideChar(CP_UTF8, 0, name, -1, w, 128)) return false;
    if (FAILED(PSGetPropertyKeyFromName(w, k))) return false;
    if (vt) {
        *vt = VT_LPWSTR;
        IPropertyDescription *d = NULL;
        if (SUCCEEDED(PSGetPropertyDescription(k, &IID_IPropertyDescription, (void **)&d))) {
            IPropertyDescription_GetPropertyType(d, vt);
            IPropertyDescription_Release(d);
        }
    }
    return true;
}

bool plat_props_get(PlatProps *p, const char *name, char *out, int cap) {
    if (out && cap > 0) out[0] = 0;
    PROPERTYKEY k;
    if (!p || !out || cap < 1 || !key_of(name, &k, NULL)) return false;
    PROPVARIANT v;
    PropVariantInit(&v);
    if (FAILED(IPropertyStore_GetValue(p->store, &k, &v))) return false;
    bool all = true;
    if (v.vt == VT_FILETIME) {
        SYSTEMTIME utc, s;      /* the rules of daylight saving of the date itself, as parse_local_time has them */
        if (FileTimeToSystemTime(&v.filetime, &utc) && SystemTimeToTzSpecificLocalTime(NULL, &utc, &s))
            snprintf(out, (size_t)cap, "%04u-%02u-%02u %02u:%02u:%02u", s.wYear, s.wMonth, s.wDay, s.wHour, s.wMinute,
                     s.wSecond);
    } else if (v.vt != VT_EMPTY) {
        PWSTR s = NULL;
        all = SUCCEEDED(PropVariantToStringAlloc(&v, &s)) && to_utf8(s, out, cap);
        CoTaskMemFree(s);
    }
    PropVariantClear(&v);
    return all;
}

bool plat_props_writable(PlatProps *p, const char *name) {
    PROPERTYKEY k;
    if (!p || !key_of(name, &k, NULL)) return false;
    if (!p->caps) return true;
    return IPropertyStoreCapabilities_IsPropertyWritable(p->caps, &k) == S_OK;
}

static bool parse_local_time(const char *s, FILETIME *out) {
    SYSTEMTIME st = { 0 };
    unsigned y, mo, d, h = 0, mi = 0, sec = 0;
    int n = sscanf(s, "%u-%u-%u %u:%u:%u", &y, &mo, &d, &h, &mi, &sec);
    if (n < 3) return false;
    st.wYear = (WORD)y; st.wMonth = (WORD)mo; st.wDay = (WORD)d;
    st.wHour = (WORD)h; st.wMinute = (WORD)mi; st.wSecond = (WORD)sec;
    SYSTEMTIME utc;
    if (!TzSpecificLocalTimeToSystemTime(NULL, &st, &utc)) return false;
    return SystemTimeToFileTime(&utc, out) != 0;
}

bool plat_props_set(PlatProps *p, const char *name, const char *value) {
    PROPERTYKEY k;
    VARTYPE vt;
    if (!p || !key_of(name, &k, &vt)) return false;
    PROPVARIANT v;
    PropVariantInit(&v);
    HRESULT hr = S_OK;
    if (value && value[0]) {
        wchar_t *w = to_wide(value);
        if (!w) return false;
        switch (vt) {
        case VT_VECTOR | VT_LPWSTR: hr = InitPropVariantFromStringAsVector(w, &v); break;
        case VT_UI4: v.vt = VT_UI4; v.ulVal = (ULONG)wcstoul(w, NULL, 10); break;
        case VT_UI2: v.vt = VT_UI2; v.uiVal = (USHORT)wcstoul(w, NULL, 10); break;
        case VT_I4: v.vt = VT_I4; v.lVal = (LONG)wcstol(w, NULL, 10); break;
        case VT_FILETIME: {
            FILETIME ft;
            hr = parse_local_time(value, &ft) ? InitPropVariantFromFileTime(&ft, &v) : E_INVALIDARG;
            break;
        }
        default:   /* the inline InitPropVariantFromString is C++ only */
            hr = SHStrDupW(w, &v.pwszVal);
            if (SUCCEEDED(hr)) v.vt = VT_LPWSTR;
            break;
        }
        free(w);
    }
    if (SUCCEEDED(hr)) hr = IPropertyStore_SetValue(p->store, &k, &v);
    PropVariantClear(&v);
    return SUCCEEDED(hr);
}

bool plat_props_commit(PlatProps *p) { return p && SUCCEEDED(IPropertyStore_Commit(p->store)); }

/* ---- the image codecs ------------------------------------------------------------------------------------------- */

static IWICImagingFactory *wic(void) {
    IWICImagingFactory *f = NULL;
    if (FAILED(CoCreateInstance(&CLSID_WICImagingFactory, NULL, CLSCTX_INPROC_SERVER, &IID_IWICImagingFactory, (void **)&f)))
        return NULL;
    return f;
}

/* The EXIF orientation (1 to 8) of a frame: 1 when it has none. */
static int orientation(IWICBitmapFrameDecode *fr) {
    IWICMetadataQueryReader *q = NULL;
    int o = 1;
    if (FAILED(IWICBitmapFrameDecode_GetMetadataQueryReader(fr, &q))) return 1;
    static const wchar_t *const where[] = { L"/app1/ifd/{ushort=274}", L"/ifd/{ushort=274}" };
    for (int i = 0; i < 2 && o == 1; i++) {
        PROPVARIANT v;
        PropVariantInit(&v);
        if (SUCCEEDED(IWICMetadataQueryReader_GetMetadataByName(q, where[i], &v)) && v.vt == VT_UI2 && v.uiVal >= 1 &&
            v.uiVal <= 8)
            o = v.uiVal;
        PropVariantClear(&v);
    }
    IWICMetadataQueryReader_Release(q);
    return o;
}

static WICBitmapTransformOptions transform_of(int o) {
    switch (o) {
    case 2: return WICBitmapTransformFlipHorizontal;
    case 3: return WICBitmapTransformRotate180;
    case 4: return WICBitmapTransformFlipVertical;
    case 5: return (WICBitmapTransformOptions)(WICBitmapTransformRotate270 | WICBitmapTransformFlipHorizontal);
    case 6: return WICBitmapTransformRotate90;
    case 7: return (WICBitmapTransformOptions)(WICBitmapTransformRotate90 | WICBitmapTransformFlipHorizontal);
    case 8: return WICBitmapTransformRotate270;
    default: return WICBitmapTransformRotate0;
    }
}

static IWICBitmapFrameDecode *open_frame(IWICImagingFactory *f, const wchar_t *path, IWICBitmapDecoder **dec) {
    IWICBitmapFrameDecode *fr = NULL;
    *dec = NULL;
    if (FAILED(IWICImagingFactory_CreateDecoderFromFilename(f, path, NULL, GENERIC_READ, WICDecodeMetadataCacheOnDemand, dec)))
        return NULL;
    if (FAILED(IWICBitmapDecoder_GetFrame(*dec, 0, &fr))) {
        IWICBitmapDecoder_Release(*dec);
        *dec = NULL;
        return NULL;
    }
    return fr;
}

bool plat_image_size(const PlatChar *path, int *w, int *h) {
    IWICImagingFactory *f = wic();
    if (!f) return false;
    IWICBitmapDecoder *dec;
    IWICBitmapFrameDecode *fr = open_frame(f, path, &dec);
    bool ok = false;
    if (fr) {
        UINT a = 0, b = 0;
        if (SUCCEEDED(IWICBitmapFrameDecode_GetSize(fr, &a, &b)) && a && b) {
            int o = orientation(fr);
            bool turned = o >= 5;
            *w = (int)(turned ? b : a);
            *h = (int)(turned ? a : b);
            ok = true;
        }
        IWICBitmapFrameDecode_Release(fr);
        IWICBitmapDecoder_Release(dec);
    }
    IWICImagingFactory_Release(f);
    return ok;
}

/* The metadata of a JPEG for a new JPEG, with the orientation set to 1 (the pixels are turned already). */
static void copy_metadata(IWICBitmapFrameDecode *src, IWICBitmapFrameEncode *dst) {
    IWICMetadataBlockReader *r = NULL;
    IWICMetadataBlockWriter *w = NULL;
    if (SUCCEEDED(IWICBitmapFrameDecode_QueryInterface(src, &IID_IWICMetadataBlockReader, (void **)&r)) &&
        SUCCEEDED(IWICBitmapFrameEncode_QueryInterface(dst, &IID_IWICMetadataBlockWriter, (void **)&w)) &&
        SUCCEEDED(IWICMetadataBlockWriter_InitializeFromBlockReader(w, r))) {
        IWICMetadataQueryWriter *q = NULL;
        if (SUCCEEDED(IWICBitmapFrameEncode_GetMetadataQueryWriter(dst, &q))) {
            PROPVARIANT v;
            PropVariantInit(&v);
            v.vt = VT_UI2;
            v.uiVal = 1;
            IWICMetadataQueryWriter_SetMetadataByName(q, L"/app1/ifd/{ushort=274}", &v);
            IWICMetadataQueryWriter_Release(q);
        }
    }
    if (w) IWICMetadataBlockWriter_Release(w);
    if (r) IWICMetadataBlockReader_Release(r);
}

bool plat_image_write(const PlatChar *src, const PlatChar *dst, PlatImageFormat format, int w, int h, int quality) {
    const GUID *container, *pixels;
    switch (format) {
    case PLAT_IMG_JPEG: container = &GUID_ContainerFormatJpeg; pixels = &GUID_WICPixelFormat24bppBGR; break;
    case PLAT_IMG_PNG: container = &GUID_ContainerFormatPng; pixels = &GUID_WICPixelFormat32bppBGRA; break;
    case PLAT_IMG_BMP: container = &GUID_ContainerFormatBmp; pixels = &GUID_WICPixelFormat24bppBGR; break;
    case PLAT_IMG_TIFF: container = &GUID_ContainerFormatTiff; pixels = &GUID_WICPixelFormat32bppBGRA; break;
    case PLAT_IMG_GIF: container = &GUID_ContainerFormatGif; pixels = &GUID_WICPixelFormat8bppIndexed; break;
    default: return false;
    }
    if (!src || !dst || w < 1 || h < 1) return false;
    IWICImagingFactory *f = wic();
    if (!f) return false;
    bool ok = false, made = false;
    IWICBitmapDecoder *dec = NULL;
    IWICBitmapFrameDecode *fr = open_frame(f, src, &dec);
    IWICBitmapFlipRotator *turn = NULL;
    IWICBitmap *turned = NULL;
    IWICBitmapScaler *scale = NULL;
    IWICFormatConverter *conv = NULL;
    IWICPalette *pal = NULL;
    IWICStream *stream = NULL;
    IWICBitmapEncoder *enc = NULL;
    IWICBitmapFrameEncode *out = NULL;
    IPropertyBag2 *bag = NULL;
    IWICFormatConverter *clear = NULL;
    IWICBitmap *flat = NULL;
    BYTE *px = NULL;
    if (!fr) goto done;
    IWICBitmapSource *at = (IWICBitmapSource *)fr;
    /* JPEG and BMP keep no transparency: such pixels go on white, not on the colour that is stored below them. A JPEG has none. */
    GUID from = GUID_NULL;
    IWICBitmapDecoder_GetContainerFormat(dec, &from);
    const bool on_white = (format == PLAT_IMG_JPEG || format == PLAT_IMG_BMP) && !IsEqualGUID(&from, &GUID_ContainerFormatJpeg);
    WICBitmapTransformOptions t = transform_of(orientation(fr));
    if (t != WICBitmapTransformRotate0) {
        /* turn a copy in memory: a turn of the decoder itself reads the file again for each strip */
        if (FAILED(IWICImagingFactory_CreateBitmapFromSource(f, at, WICBitmapCacheOnLoad, &turned))) goto done;
        if (FAILED(IWICImagingFactory_CreateBitmapFlipRotator(f, &turn)) ||
            FAILED(IWICBitmapFlipRotator_Initialize(turn, (IWICBitmapSource *)turned, t)))
            goto done;
        at = (IWICBitmapSource *)turn;
    }
    if (on_white) {        /* before the scale, so the hidden colours do not go into the pixels next to them */
        if (FAILED(IWICImagingFactory_CreateFormatConverter(f, &clear)) ||
            FAILED(IWICFormatConverter_Initialize(clear, at, &GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, NULL, 0,
                                                  WICBitmapPaletteTypeCustom)))
            goto done;
        at = (IWICBitmapSource *)clear;
    }
    UINT sw = 0, sh = 0;
    IWICBitmapSource_GetSize(at, &sw, &sh);
    if ((int)sw != w || (int)sh != h) {
        if (FAILED(IWICImagingFactory_CreateBitmapScaler(f, &scale)) ||
            FAILED(IWICBitmapScaler_Initialize(scale, at, (UINT)w, (UINT)h, WICBitmapInterpolationModeFant)))
            goto done;
        at = (IWICBitmapSource *)scale;
    }
    if (on_white) {
        const unsigned long long bytes = (unsigned long long)w * (unsigned)h * 4;
        if (bytes > 0x7FFFFFFFu || !(px = malloc((size_t)bytes)) ||
            FAILED(IWICBitmapSource_CopyPixels(at, NULL, (UINT)w * 4, (UINT)bytes, px)))
            goto done;
        for (size_t i = 0, n = (size_t)w * (size_t)h; i < n; i++) {   /* in place: the 3 bytes never pass the 4 */
            const int white = 255 - px[i * 4 + 3];
            for (int c = 0; c < 3; c++) {
                const int v = px[i * 4 + c] + white;
                px[i * 3 + c] = (BYTE)(v > 255 ? 255 : v);
            }
        }
        if (FAILED(IWICImagingFactory_CreateBitmapFromMemory(f, (UINT)w, (UINT)h, &GUID_WICPixelFormat24bppBGR, (UINT)w * 3,
                                                             (UINT)w * 3 * (UINT)h, px, &flat)))
            goto done;
        at = (IWICBitmapSource *)flat;
    }
    if (FAILED(IWICImagingFactory_CreateFormatConverter(f, &conv))) goto done;
    if (format == PLAT_IMG_GIF) {
        if (FAILED(IWICImagingFactory_CreatePalette(f, &pal)) || FAILED(IWICPalette_InitializeFromBitmap(pal, at, 256, FALSE)) ||
            FAILED(IWICFormatConverter_Initialize(conv, at, pixels, WICBitmapDitherTypeErrorDiffusion, pal, 0,
                                                  WICBitmapPaletteTypeCustom)))
            goto done;
    } else if (FAILED(IWICFormatConverter_Initialize(conv, at, pixels, WICBitmapDitherTypeNone, NULL, 0,
                                                     WICBitmapPaletteTypeCustom))) {
        goto done;
    }
    if (FAILED(IWICImagingFactory_CreateStream(f, &stream)) ||
        FAILED(IWICStream_InitializeFromFilename(stream, dst, GENERIC_WRITE)))
        goto done;
    made = true;
    if (FAILED(IWICImagingFactory_CreateEncoder(f, container, NULL, &enc)) ||
        FAILED(IWICBitmapEncoder_Initialize(enc, (IStream *)stream, WICBitmapEncoderNoCache)) ||
        FAILED(IWICBitmapEncoder_CreateNewFrame(enc, &out, &bag)))
        goto done;
    if (format == PLAT_IMG_JPEG && bag) {
        PROPBAG2 opt = { 0 };
        opt.pstrName = L"ImageQuality";
        VARIANT v;
        VariantInit(&v);
        v.vt = VT_R4;
        v.fltVal = (quality >= 1 && quality <= 100 ? quality : 90) / 100.0f;
        IPropertyBag2_Write(bag, 1, &opt, &v);
    }
    if (FAILED(IWICBitmapFrameEncode_Initialize(out, bag)) || FAILED(IWICBitmapFrameEncode_SetSize(out, (UINT)w, (UINT)h)))
        goto done;
    WICPixelFormatGUID want = *pixels;
    if (FAILED(IWICBitmapFrameEncode_SetPixelFormat(out, &want))) goto done;
    if (pal && FAILED(IWICBitmapFrameEncode_SetPalette(out, pal))) goto done;
    if (format == PLAT_IMG_JPEG) {
        GUID was;
        if (SUCCEEDED(IWICBitmapDecoder_GetContainerFormat(dec, &was)) && IsEqualGUID(&was, &GUID_ContainerFormatJpeg))
            copy_metadata(fr, out);
    }
    if (FAILED(IWICBitmapFrameEncode_WriteSource(out, (IWICBitmapSource *)conv, NULL)) ||
        FAILED(IWICBitmapFrameEncode_Commit(out)) || FAILED(IWICBitmapEncoder_Commit(enc)))
        goto done;
    ok = true;
done:
    if (bag) IPropertyBag2_Release(bag);
    if (out) IWICBitmapFrameEncode_Release(out);
    if (enc) IWICBitmapEncoder_Release(enc);
    if (stream) IWICStream_Release(stream);
    if (pal) IWICPalette_Release(pal);
    if (conv) IWICFormatConverter_Release(conv);
    if (flat) IWICBitmap_Release(flat);
    free(px);
    if (scale) IWICBitmapScaler_Release(scale);
    if (clear) IWICFormatConverter_Release(clear);
    if (turn) IWICBitmapFlipRotator_Release(turn);
    if (turned) IWICBitmap_Release(turned);
    if (fr) IWICBitmapFrameDecode_Release(fr);
    if (dec) IWICBitmapDecoder_Release(dec);
    IWICImagingFactory_Release(f);
    if (!ok && made) DeleteFileW(dst);
    return ok;
}

unsigned char *plat_image_pixels(const PlatChar *path, int *w, int *h) {
    IWICImagingFactory *f = wic();
    if (!f) return NULL;
    IWICBitmapDecoder *dec = NULL;
    IWICBitmapFrameDecode *fr = open_frame(f, path, &dec);
    IWICFormatConverter *conv = NULL;
    BYTE *px = NULL;
    UINT a = 0, b = 0;
    if (fr && SUCCEEDED(IWICBitmapFrameDecode_GetSize(fr, &a, &b)) && a && b && (unsigned long long)a * b <= 64000000u &&
        SUCCEEDED(IWICImagingFactory_CreateFormatConverter(f, &conv)) &&
        SUCCEEDED(IWICFormatConverter_Initialize(conv, (IWICBitmapSource *)fr, &GUID_WICPixelFormat32bppRGBA, WICBitmapDitherTypeNone, NULL, 0,
                                                 WICBitmapPaletteTypeCustom)) &&
        (px = malloc((size_t)a * b * 4)) != NULL) {
        if (SUCCEEDED(IWICFormatConverter_CopyPixels(conv, NULL, a * 4, a * b * 4, px))) {
            *w = (int)a;
            *h = (int)b;
        } else {
            free(px);
            px = NULL;
        }
    }
    if (conv) IWICFormatConverter_Release(conv);
    if (fr) IWICBitmapFrameDecode_Release(fr);
    if (dec) IWICBitmapDecoder_Release(dec);
    IWICImagingFactory_Release(f);
    return px;
}

/* The part goes to a BMP file next to dst, and plat_image_write makes the JPEG from it. */
bool plat_image_crop(const PlatChar *src, const PlatChar *dst, int x, int y, int side, int out_side, int quality) {
    int w = 0, h = 0;
    unsigned char *px = plat_image_pixels(src, &w, &h);
    wchar_t part[MAX_PATH * 4];
    bool ok = px && side > 0 && x >= 0 && y >= 0 && x + side <= w && y + side <= h && _snwprintf_s(part, MAX_PATH * 4, _TRUNCATE, L"%ls.bmp", dst) > 0;
    HANDLE to = ok ? CreateFileW(part, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL) : INVALID_HANDLE_VALUE;
    if (to != INVALID_HANDLE_VALUE) {
        const DWORD stride = ((DWORD)side * 3 + 3) & ~3u, bytes = stride * (DWORD)side;
        BITMAPFILEHEADER head = { .bfType = 0x4D42, .bfSize = sizeof head + sizeof(BITMAPINFOHEADER) + bytes, .bfOffBits = sizeof head + sizeof(BITMAPINFOHEADER) };
        BITMAPINFOHEADER info = { .biSize = sizeof info, .biWidth = side, .biHeight = side, .biPlanes = 1, .biBitCount = 24, .biSizeImage = bytes };
        BYTE *rows = calloc(1, bytes);
        for (int r = 0; rows && r < side; r++)   /* a BMP starts with its last row, in the order B, G, R */
            for (int c = 0; c < side; c++) {
                const unsigned char *p = px + ((size_t)(y + side - 1 - r) * (size_t)w + (size_t)(x + c)) * 4;
                BYTE *q = rows + (size_t)r * stride + (size_t)c * 3;
                q[0] = p[2];
                q[1] = p[1];
                q[2] = p[0];
            }
        DWORD put = 0;
        ok = rows && WriteFile(to, &head, sizeof head, &put, NULL) && WriteFile(to, &info, sizeof info, &put, NULL) && WriteFile(to, rows, bytes, &put, NULL) && put == bytes;
        CloseHandle(to);
        free(rows);
        ok = ok && plat_image_write(part, dst, PLAT_IMG_JPEG, out_side, out_side, quality);
        DeleteFileW(part);
    } else ok = false;
    free(px);
    return ok;
}
