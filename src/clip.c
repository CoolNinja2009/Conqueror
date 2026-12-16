/* clip.c: files on the Windows clipboard. See clip.h. */
#define COBJMACROS
#include <windows.h>
#include <ole2.h>
#include <shellapi.h>
#include <shlobj.h>
#include <wincodec.h>
#include <stdlib.h>
#include <string.h>
#include "clip.h"
#include "util.h"

static IDataObject *owned;

static UINT effect_format(void) {
    static UINT f;
    if (!f) f = RegisterClipboardFormatW(CFSTR_PREFERREDDROPEFFECT);
    return f;
}

IDataObject *clip_shell_data(const wchar_t *const *paths, int n) {
    if (n <= 0 || !paths) return NULL;
    PIDLIST_ABSOLUTE *ids = calloc((size_t)n, sizeof *ids);
    if (!ids) return NULL;
    int k = 0;
    while (k < n && paths[k] && paths[k][0] && SUCCEEDED(SHParseDisplayName(paths[k], NULL, &ids[k], 0, NULL))) k++;
    IDataObject *obj = NULL;
    if (k == n) {
        IShellItemArray *arr = NULL;
        if (SUCCEEDED(SHCreateShellItemArrayFromIDLists((UINT)n, (PCIDLIST_ABSOLUTE_ARRAY)ids, &arr))) {
            IShellItemArray_BindToHandler(arr, NULL, &BHID_DataObject, &IID_IDataObject, (void **)&obj);
            IShellItemArray_Release(arr);
        }
        if (!obj) SHCreateDataObject(NULL, (UINT)n, (PCUITEMID_CHILD_ARRAY)ids, NULL, &IID_IDataObject, (void **)&obj);
    }
    for (int i = 0; i < n; i++) CoTaskMemFree(ids[i]);
    free(ids);
    return obj;
}

bool clip_data_effect(IDataObject *obj, const wchar_t *format, uint32_t effect) {
    CLIPFORMAT cf = (CLIPFORMAT)RegisterClipboardFormatW(format);
    if (!obj || !cf) return false;
    HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, sizeof(DWORD));
    if (!mem) return false;
    DWORD *value = GlobalLock(mem);
    if (!value) { GlobalFree(mem); return false; }
    *value = effect;
    GlobalUnlock(mem);
    FORMATETC fmt = { cf, NULL, DVASPECT_CONTENT, -1, TYMED_HGLOBAL };
    STGMEDIUM medium = { .tymed = TYMED_HGLOBAL, .hGlobal = mem };
    if (SUCCEEDED(IDataObject_SetData(obj, &fmt, &medium, TRUE))) return true;
    GlobalFree(mem);
    return false;
}

static void release_owned(void) {
    if (owned) IDataObject_Release(owned);
    owned = NULL;
}

void clip_flush(void) {
    if (owned && OleIsCurrentClipboard(owned) == S_OK) OleFlushClipboard();
    release_owned();
}

void *clip_hdrop_make(const wchar_t *const *paths, int count) {
    if (count <= 0) return NULL;
    size_t chars = 1;   /* the list ends with an empty name */
    for (int i = 0; i < count; i++) {
        if (!paths[i] || !paths[i][0]) return NULL;
        chars += wcslen(paths[i]) + 1;
    }
    HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, sizeof(DROPFILES) + chars * sizeof(wchar_t));
    if (!mem) return NULL;
    DROPFILES *df = GlobalLock(mem);
    if (!df) { GlobalFree(mem); return NULL; }
    df->pFiles = sizeof(DROPFILES);
    df->fWide = TRUE;
    wchar_t *w = (wchar_t *)(df + 1);
    for (int i = 0; i < count; i++) {
        size_t n = wcslen(paths[i]);
        memcpy(w, paths[i], n * sizeof(wchar_t));
        w += n + 1;
    }
    GlobalUnlock(mem);
    return mem;
}

int clip_hdrop_read(void *hglobal, wchar_t ***out) {
    *out = NULL;
    if (!hglobal) return 0;
    HDROP drop = (HDROP)hglobal;
    UINT n = DragQueryFileW(drop, 0xFFFFFFFF, NULL, 0);
    if (!n) return 0;
    wchar_t **list = calloc(n, sizeof *list);
    if (!list) return 0;
    int got = 0;
    for (UINT i = 0; i < n; i++) {
        UINT len = DragQueryFileW(drop, i, NULL, 0);
        wchar_t *p = malloc((len + 1) * sizeof(wchar_t));
        if (!p) continue;
        DragQueryFileW(drop, i, p, len + 1);
        if (p[0]) list[got++] = p;
        else free(p);
    }
    if (!got) { free(list); return 0; }
    *out = list;
    return got;
}

void clip_free_list(wchar_t **list, int count) {
    for (int i = 0; list && i < count; i++) free(list[i]);
    free(list);
}

static bool open_clipboard(void *owner) {
    for (int tries = 0; tries < 10; tries++) {   /* another program may hold it for a moment */
        if (OpenClipboard((HWND)owner)) return true;
        Sleep(10);
    }
    return false;
}

bool clip_put_files(const wchar_t *const *paths, int count, bool cut, void *owner) {
    DWORD preferred = cut ? DROPEFFECT_MOVE : DROPEFFECT_COPY;
    IDataObject *obj = clip_shell_data(paths, count);
    if (obj) {
        FORMATETC fmt = { CF_HDROP, NULL, DVASPECT_CONTENT, -1, TYMED_HGLOBAL };
        if (SUCCEEDED(IDataObject_QueryGetData(obj, &fmt)) && clip_data_effect(obj, CFSTR_PREFERREDDROPEFFECT, preferred) &&
            SUCCEEDED(OleSetClipboard(obj))) {
            release_owned();
            owned = obj;
            return true;
        }
        IDataObject_Release(obj);
    }
    HGLOBAL drop = clip_hdrop_make(paths, count);
    if (!drop) return false;
    HGLOBAL effect = GlobalAlloc(GMEM_MOVEABLE, sizeof(DWORD));
    if (effect) {
        DWORD *e = GlobalLock(effect);
        if (e) { *e = preferred; GlobalUnlock(effect); }
        else { GlobalFree(effect); effect = NULL; }
    }
    if (!open_clipboard(owner)) {
        GlobalFree(drop);
        if (effect) GlobalFree(effect);
        return false;
    }
    EmptyClipboard();
    release_owned();
    bool ok = SetClipboardData(CF_HDROP, drop) != NULL;
    if (!ok) GlobalFree(drop);
    if (effect && !SetClipboardData(effect_format(), effect)) GlobalFree(effect);
    CloseClipboard();
    return ok;
}

bool clip_has_files(void) { return IsClipboardFormatAvailable(CF_HDROP) != 0; }
bool clip_has_text(void) { return IsClipboardFormatAvailable(CF_UNICODETEXT) != 0; }

wchar_t *clip_text_copy(void *owner) {
    if (!clip_has_text() || !open_clipboard(owner)) return NULL;
    HGLOBAL block = GetClipboardData(CF_UNICODETEXT);
    const wchar_t *text = block ? GlobalLock(block) : NULL;
    wchar_t *copy = NULL;
    if (text) {
        const wchar_t *end = wmemchr(text, 0, GlobalSize(block) / sizeof *text);
        if (end && end != text) copy = w_dup(text);
        GlobalUnlock(block);
    }
    CloseClipboard();
    return copy;
}

bool clip_has_image(void) { return IsClipboardFormatAvailable(CF_BITMAP) != 0; }

void *clip_encode_png(void *bitmap, uint32_t *count) {
    *count = 0;
    IWICImagingFactory *factory = NULL;
    IWICBitmap *source = NULL;
    IWICBitmapEncoder *encoder = NULL;
    IWICBitmapFrameEncode *frame = NULL;
    IWICFormatConverter *pixels = NULL;
    IStream *stream = NULL;
    HGLOBAL memory = NULL;
    void *copy = NULL;
    HRESULT hr = CoCreateInstance(&CLSID_WICImagingFactory, NULL, CLSCTX_INPROC_SERVER, &IID_IWICImagingFactory,
                                  (void **)&factory);
    if (SUCCEEDED(hr)) hr = IWICImagingFactory_CreateBitmapFromHBITMAP(factory, (HBITMAP)bitmap, NULL, WICBitmapIgnoreAlpha, &source);
    if (SUCCEEDED(hr)) hr = IWICImagingFactory_CreateFormatConverter(factory, &pixels);
    if (SUCCEEDED(hr)) hr = IWICFormatConverter_Initialize(pixels, (IWICBitmapSource *)source, &GUID_WICPixelFormat24bppBGR,
                                                          WICBitmapDitherTypeNone, NULL, 0, WICBitmapPaletteTypeCustom);
    if (SUCCEEDED(hr)) hr = CreateStreamOnHGlobal(NULL, TRUE, &stream);
    if (SUCCEEDED(hr)) hr = IWICImagingFactory_CreateEncoder(factory, &GUID_ContainerFormatPng, NULL, &encoder);
    if (SUCCEEDED(hr)) hr = IWICBitmapEncoder_Initialize(encoder, stream, WICBitmapEncoderNoCache);
    if (SUCCEEDED(hr)) hr = IWICBitmapEncoder_CreateNewFrame(encoder, &frame, NULL);
    if (SUCCEEDED(hr)) hr = IWICBitmapFrameEncode_Initialize(frame, NULL);
    if (SUCCEEDED(hr)) hr = IWICBitmapFrameEncode_WriteSource(frame, (IWICBitmapSource *)pixels, NULL);
    if (SUCCEEDED(hr)) hr = IWICBitmapFrameEncode_Commit(frame);
    if (SUCCEEDED(hr)) hr = IWICBitmapEncoder_Commit(encoder);
    if (SUCCEEDED(hr)) hr = GetHGlobalFromStream(stream, &memory);
    STATSTG stat;
    if (SUCCEEDED(hr) && SUCCEEDED(IStream_Stat(stream, &stat, STATFLAG_NONAME)) && !stat.cbSize.HighPart &&
        stat.cbSize.LowPart && stat.cbSize.LowPart <= GlobalSize(memory)) {
        void *bytes = GlobalLock(memory);
        if (bytes) {
            copy = malloc(stat.cbSize.LowPart);
            if (copy) { *count = stat.cbSize.LowPart; memcpy(copy, bytes, *count); }
            GlobalUnlock(memory);
        }
    }
    if (frame) IWICBitmapFrameEncode_Release(frame);
    if (encoder) IWICBitmapEncoder_Release(encoder);
    if (stream) IStream_Release(stream);
    if (pixels) IWICFormatConverter_Release(pixels);
    if (source) IWICBitmap_Release(source);
    if (factory) IWICImagingFactory_Release(factory);
    return copy;
}

void *clip_png_copy(void *owner, uint32_t *count) {
    *count = 0;
    if (!clip_has_image() || !open_clipboard(owner)) return NULL;
    HBITMAP bitmap = GetClipboardData(CF_BITMAP);
    HBITMAP copy = bitmap ? CopyImage(bitmap, IMAGE_BITMAP, 0, 0, LR_CREATEDIBSECTION) : NULL;
    CloseClipboard();
    if (!copy) return NULL;
    void *data = clip_encode_png(copy, count);
    DeleteObject(copy);
    return data;
}

uint32_t clip_seq(void) { return GetClipboardSequenceNumber(); }

int clip_get_files(wchar_t ***out, bool *cut, void *owner) {
    *out = NULL;
    if (cut) *cut = false;
    IDataObject *obj = NULL;
    if (clip_has_files() && SUCCEEDED(OleGetClipboard(&obj))) {
        FORMATETC fmt = { CF_HDROP, NULL, DVASPECT_CONTENT, -1, TYMED_HGLOBAL };
        STGMEDIUM medium = { 0 };
        int n = 0;
        if (SUCCEEDED(IDataObject_GetData(obj, &fmt, &medium))) {
            if (medium.tymed == TYMED_HGLOBAL) n = clip_hdrop_read(medium.hGlobal, out);
            ReleaseStgMedium(&medium);
        }
        fmt.cfFormat = (CLIPFORMAT)effect_format();
        if (n && cut && SUCCEEDED(IDataObject_GetData(obj, &fmt, &medium))) {
            if (medium.tymed == TYMED_HGLOBAL && GlobalSize(medium.hGlobal) >= sizeof(DWORD)) {
                DWORD *effect = GlobalLock(medium.hGlobal);
                if (effect) { *cut = (*effect & DROPEFFECT_MOVE) && !(*effect & DROPEFFECT_COPY); GlobalUnlock(medium.hGlobal); }
            }
            ReleaseStgMedium(&medium);
        }
        IDataObject_Release(obj);
        if (n) return n;
    }
    if (!clip_has_files() || !open_clipboard(owner)) return 0;
    int n = clip_hdrop_read(GetClipboardData(CF_HDROP), out);
    HANDLE effect = GetClipboardData(effect_format());
    if (n && cut && effect && GlobalSize(effect) >= sizeof(DWORD)) {
        DWORD *e = GlobalLock(effect);
        /* a move only when the source offered nothing else: Explorer's Cut is DROPEFFECT_MOVE alone */
        if (e) { *cut = (*e & DROPEFFECT_MOVE) && !(*e & DROPEFFECT_COPY); GlobalUnlock(effect); }
    }
    CloseClipboard();
    return n;
}

void clip_moved(uint32_t seq, void *owner) {
    IDataObject *obj = NULL;
    if (clip_seq() == seq && SUCCEEDED(OleGetClipboard(&obj))) {
        if (clip_seq() == seq) {
            /* We already moved the originals. Only acknowledge success when the source knows that. */
            bool informed = clip_data_effect(obj, CFSTR_PERFORMEDDROPEFFECT, DROPEFFECT_NONE);
            clip_data_effect(obj, CFSTR_LOGICALPERFORMEDDROPEFFECT, DROPEFFECT_MOVE);
            if (informed) clip_data_effect(obj, CFSTR_PASTESUCCEEDED, DROPEFFECT_MOVE);
        }
        IDataObject_Release(obj);
    }
    if (clip_seq() != seq || !open_clipboard(owner)) return;
    if (clip_seq() == seq) EmptyClipboard();
    CloseClipboard();
}
