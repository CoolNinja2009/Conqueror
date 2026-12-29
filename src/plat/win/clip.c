/* clip.c: the Windows clipboard, OLE data objects, WIC for pictures, and virtual files (plat_clip.h). */
#define COBJMACROS
#include "win.h"
#include <ole2.h>
#include <shellapi.h>
#include <shlobj.h>
#include <wincodec.h>
#include <limits.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#include "../plat_clip.h"
#include "../../util.h"

_Static_assert(PLAT_CLIP_EFFECT_NONE == DROPEFFECT_NONE && PLAT_CLIP_EFFECT_COPY == DROPEFFECT_COPY &&
               PLAT_CLIP_EFFECT_MOVE == DROPEFFECT_MOVE && PLAT_CLIP_EFFECT_LINK == DROPEFFECT_LINK, "drop effects");
_Static_assert(PLAT_PATH_MAX == MAX_PATH, "FILEDESCRIPTORW names");

#define DATA(d) ((IDataObject *)(d))

static IDataObject *owned;

/* A hidden test (plat_test_run) has its own clipboard: `owned`, this text and this number. The clipboard of the user stays as it is. */
static wchar_t *test_text;
static uint32_t test_seq;

static UINT effect_format(void) {
    static UINT f;
    if (!f) f = RegisterClipboardFormatW(CFSTR_PREFERREDDROPEFFECT);
    return f;
}

/* ---- data objects ---------------------------------------------------------------------------------------------- */

PlatClipData *plat_clip_shell_data(const PlatChar *const *paths, int n) {
    if (n <= 0 || !paths) return NULL;
    PIDLIST_ABSOLUTE *ids = calloc((size_t)n, sizeof *ids);
    if (!ids) return NULL;
    int k = 0;
    /* The shell reads "name." as "name", another item. No shell data then: the clipboard gets the plain list. */
    while (k < n && paths[k] && paths[k][0] && !path_dotted(paths[k]) && SUCCEEDED(SHParseDisplayName(paths[k], NULL, &ids[k], 0, NULL))) k++;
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
    return (PlatClipData *)obj;
}

bool plat_clip_data_effect(PlatClipData *data, const PlatChar *format, uint32_t effect) {
    IDataObject *obj = DATA(data);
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

void plat_clip_data_release(PlatClipData *data) {
    if (data) IDataObject_Release(DATA(data));
}

PlatClipData *plat_clip_get(void) {
    if (plat_test_run()) {
        if (owned) IDataObject_AddRef(owned);
        return (PlatClipData *)owned;
    }
    IDataObject *obj = NULL;
    if (FAILED(OleGetClipboard(&obj))) return NULL;
    return (PlatClipData *)obj;
}

PlatClipHandoff *plat_clip_handoff(PlatClipData *data) {
    IStream *stream = NULL;
    if (FAILED(CoMarshalInterThreadInterfaceInStream(&IID_IDataObject, (IUnknown *)DATA(data), &stream))) return NULL;
    return (PlatClipHandoff *)stream;
}

PlatResult plat_clip_handoff_take(PlatClipHandoff *h, PlatClipData **out) {
    IDataObject *obj = NULL;
    HRESULT hr = CoGetInterfaceAndReleaseStream((IStream *)h, &IID_IDataObject, (void **)&obj);
    *out = (PlatClipData *)obj;
    return hr;
}

void plat_clip_handoff_free(PlatClipHandoff *h) {
    if (!h) return;
    CoReleaseMarshalData((IStream *)h);
    IStream_Release((IStream *)h);
}

/* ---- the clipboard --------------------------------------------------------------------------------------------- */

static void release_owned(void) {
    if (owned) IDataObject_Release(owned);
    owned = NULL;
}

static void test_clear(void) {
    release_owned();
    free(test_text);
    test_text = NULL;
    test_seq++;
}

bool clip_private_text(const wchar_t *text) {
    test_clear();
    test_text = _wcsdup(text);
    return test_text != NULL;
}

void plat_clip_flush(void) {
    if (owned && OleIsCurrentClipboard(owned) == S_OK) OleFlushClipboard();
    release_owned();
}

void *plat_clip_hdrop_make(const PlatChar *const *paths, int count) {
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

int plat_clip_hdrop_read(void *hglobal, PlatChar ***out) {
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

static bool open_clipboard(void *owner) {
    for (int tries = 0; tries < 10; tries++) {   /* another program may hold it for a moment */
        if (OpenClipboard((HWND)owner)) return true;
        Sleep(10);
    }
    return false;
}

bool plat_clip_put_files(const PlatChar *const *paths, int count, bool cut, void *owner) {
    /* as File Explorer: without LINK, Windows makes "Paste shortcut" gray on the desktop and in Explorer */
    DWORD preferred = cut ? DROPEFFECT_MOVE : DROPEFFECT_COPY | DROPEFFECT_LINK;
    IDataObject *obj = DATA(plat_clip_shell_data(paths, count));
    if (obj) {
        FORMATETC fmt = { CF_HDROP, NULL, DVASPECT_CONTENT, -1, TYMED_HGLOBAL };
        if (SUCCEEDED(IDataObject_QueryGetData(obj, &fmt)) &&
            plat_clip_data_effect((PlatClipData *)obj, CFSTR_PREFERREDDROPEFFECT, preferred) &&
            (plat_test_run() || SUCCEEDED(OleSetClipboard(obj)))) {
            if (plat_test_run()) test_clear();
            release_owned();
            owned = obj;
            return true;
        }
        IDataObject_Release(obj);
    }
    if (plat_test_run()) return false;
    HGLOBAL drop = plat_clip_hdrop_make(paths, count);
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

bool plat_clip_has_files(void) { return plat_test_run() ? owned != NULL : IsClipboardFormatAvailable(CF_HDROP) != 0; }
bool plat_clip_has_text(void) { return plat_test_run() ? test_text != NULL : IsClipboardFormatAvailable(CF_UNICODETEXT) != 0; }

PlatChar *plat_clip_text(void *owner) {
    if (plat_test_run()) return test_text && test_text[0] ? _wcsdup(test_text) : NULL;
    if (!plat_clip_has_text() || !open_clipboard(owner)) return NULL;
    HGLOBAL block = GetClipboardData(CF_UNICODETEXT);
    const wchar_t *text = block ? GlobalLock(block) : NULL;
    wchar_t *copy = NULL;
    if (text) {
        const wchar_t *end = wmemchr(text, 0, GlobalSize(block) / sizeof *text);
        if (end && end != text) copy = _wcsdup(text);
        GlobalUnlock(block);
    }
    CloseClipboard();
    return copy;
}

bool plat_clip_has_image(void) { return !plat_test_run() && IsClipboardFormatAvailable(CF_BITMAP) != 0; }

void *plat_clip_encode_png(void *bitmap, uint32_t *count) {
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

void *plat_clip_png(void *owner, uint32_t *count) {
    *count = 0;
    if (!plat_clip_has_image() || !open_clipboard(owner)) return NULL;
    HBITMAP bitmap = GetClipboardData(CF_BITMAP);
    HBITMAP copy = bitmap ? CopyImage(bitmap, IMAGE_BITMAP, 0, 0, LR_CREATEDIBSECTION) : NULL;
    CloseClipboard();
    if (!copy) return NULL;
    void *data = plat_clip_encode_png(copy, count);
    DeleteObject(copy);
    return data;
}

uint32_t plat_clip_seq(void) { return plat_test_run() ? test_seq : GetClipboardSequenceNumber(); }

int plat_clip_get_files(PlatChar ***out, uint32_t *effect_out, void *owner) {
    *out = NULL;
    IDataObject *obj = plat_clip_has_files() ? DATA(plat_clip_get()) : NULL;
    if (obj) {
        FORMATETC fmt = { CF_HDROP, NULL, DVASPECT_CONTENT, -1, TYMED_HGLOBAL };
        STGMEDIUM medium = { 0 };
        int n = 0;
        if (SUCCEEDED(IDataObject_GetData(obj, &fmt, &medium))) {
            if (medium.tymed == TYMED_HGLOBAL) n = plat_clip_hdrop_read(medium.hGlobal, out);
            ReleaseStgMedium(&medium);
        }
        fmt.cfFormat = (CLIPFORMAT)effect_format();
        if (n && effect_out && SUCCEEDED(IDataObject_GetData(obj, &fmt, &medium))) {
            if (medium.tymed == TYMED_HGLOBAL && GlobalSize(medium.hGlobal) >= sizeof(DWORD)) {
                DWORD *effect = GlobalLock(medium.hGlobal);
                if (effect) { *effect_out = *effect; GlobalUnlock(medium.hGlobal); }
            }
            ReleaseStgMedium(&medium);
        }
        IDataObject_Release(obj);
        if (n) return n;
    }
    if (plat_test_run() || !plat_clip_has_files() || !open_clipboard(owner)) return 0;
    int n = plat_clip_hdrop_read(GetClipboardData(CF_HDROP), out);
    HANDLE effect = GetClipboardData(effect_format());
    if (n && effect_out && effect && GlobalSize(effect) >= sizeof(DWORD)) {
        DWORD *e = GlobalLock(effect);
        if (e) { *effect_out = *e; GlobalUnlock(effect); }
    }
    CloseClipboard();
    return n;
}

void plat_clip_moved(uint32_t seq, void *owner) {
    if (plat_test_run()) { if (test_seq == seq) test_clear(); return; }
    IDataObject *obj = NULL;
    if (plat_clip_seq() == seq && SUCCEEDED(OleGetClipboard(&obj))) {
        if (plat_clip_seq() == seq) {
            /* We already moved the originals. Only acknowledge success when the source knows that. */
            PlatClipData *data = (PlatClipData *)obj;
            bool informed = plat_clip_data_effect(data, CFSTR_PERFORMEDDROPEFFECT, DROPEFFECT_NONE);
            plat_clip_data_effect(data, CFSTR_LOGICALPERFORMEDDROPEFFECT, DROPEFFECT_MOVE);
            if (informed) plat_clip_data_effect(data, CFSTR_PASTESUCCEEDED, DROPEFFECT_MOVE);
        }
        IDataObject_Release(obj);
    }
    if (plat_clip_seq() != seq || !open_clipboard(owner)) return;
    if (plat_clip_seq() == seq) EmptyClipboard();
    CloseClipboard();
}

/* ---- virtual files --------------------------------------------------------------------------------------------- */

static CLIPFORMAT descriptor_format(void) { return (CLIPFORMAT)RegisterClipboardFormatW(CFSTR_FILEDESCRIPTORW); }

static uint32_t hresult_code(HRESULT hr) {
    return HRESULT_FACILITY(hr) == FACILITY_WIN32 ? (uint32_t)HRESULT_CODE(hr) : (uint32_t)hr;
}

bool plat_clip_has_virtual_files(void) { return !plat_test_run() && IsClipboardFormatAvailable(descriptor_format()) != 0; }

bool plat_clip_data_has_virtual_files(PlatClipData *data) {
    FORMATETC fmt = { descriptor_format(), NULL, DVASPECT_CONTENT, -1, TYMED_HGLOBAL };
    return SUCCEEDED(IDataObject_QueryGetData(DATA(data), &fmt));
}

uint32_t plat_clip_virtual_list(PlatClipData *data, PlatClipVirtual **out, int *count) {
    *out = NULL;
    *count = 0;
    FORMATETC fmt = { descriptor_format(), NULL, DVASPECT_CONTENT, -1, TYMED_HGLOBAL };
    STGMEDIUM medium = { 0 };
    HRESULT hr = IDataObject_GetData(DATA(data), &fmt, &medium);
    if (FAILED(hr)) return hresult_code(hr);
    SIZE_T bytes = medium.tymed == TYMED_HGLOBAL ? GlobalSize(medium.hGlobal) : 0;
    FILEGROUPDESCRIPTORW *group = bytes >= offsetof(FILEGROUPDESCRIPTORW, fgd) ? GlobalLock(medium.hGlobal) : NULL;
    uint32_t error = ERROR_INVALID_DATA;
    if (group && group->cItems && group->cItems <= INT_MAX &&
        group->cItems <= (bytes - offsetof(FILEGROUPDESCRIPTORW, fgd)) / sizeof group->fgd[0]) {
        int n = (int)group->cItems;
        PlatClipVirtual *list = calloc((size_t)n, sizeof *list);
        error = list ? 0 : ERROR_NOT_ENOUGH_MEMORY;
        for (int i = 0; list && i < n; i++) {
            const FILEDESCRIPTORW *d = &group->fgd[i];
            memcpy(list[i].name, d->cFileName, sizeof list[i].name);
            list[i].has_attrs = (d->dwFlags & FD_ATTRIBUTES) != 0;
            list[i].has_size = (d->dwFlags & FD_FILESIZE) != 0;
            list[i].attrs = d->dwFileAttributes;
            list[i].size = (uint64_t)d->nFileSizeHigh << 32 | d->nFileSizeLow;
            if (d->dwFlags & FD_WRITESTIME)
                list[i].written = (uint64_t)d->ftLastWriteTime.dwHighDateTime << 32 | d->ftLastWriteTime.dwLowDateTime;
        }
        if (list) { *out = list; *count = n; }
    }
    if (group) GlobalUnlock(medium.hGlobal);
    ReleaseStgMedium(&medium);
    return error;
}

static uint32_t write_chunk(HANDLE output, const void *data, DWORD n) {
    DWORD written;
    if (!WriteFile(output, data, n, &written, NULL)) return GetLastError();
    return written == n ? 0 : ERROR_WRITE_FAULT;
}

uint32_t plat_clip_virtual_save(PlatClipData *source, int i, PlatFile *out, bool known_size, uint64_t expected,
                                PlatAtomic *cancel, uint64_t *total) {
    HANDLE output = win_handle(out);
    FORMATETC fmt = { (CLIPFORMAT)RegisterClipboardFormatW(CFSTR_FILECONTENTS), NULL, DVASPECT_CONTENT, i,
                      TYMED_ISTREAM | TYMED_HGLOBAL };
    STGMEDIUM data = { 0 };
    HRESULT hr = IDataObject_GetData(DATA(source), &fmt, &data);
    if (FAILED(hr)) return hresult_code(hr);
    uint32_t error = 0;
    if (data.tymed == TYMED_ISTREAM && data.pstm) {
        char bytes[65536];
        for (;;) {
            if (plat_atomic_get(cancel)) { error = ERROR_CANCELLED; break; }
            ULONG n = 0;
            hr = IStream_Read(data.pstm, bytes, sizeof bytes, &n);
            if (FAILED(hr)) { error = hresult_code(hr); break; }
            if (n > sizeof bytes) { error = ERROR_INVALID_DATA; break; }
            if (!n) break;
            if (known_size && n > expected - *total) { error = ERROR_INVALID_DATA; break; }
            error = write_chunk(output, bytes, n);
            if (error) break;
            *total += n;
        }
    } else if (data.tymed == TYMED_HGLOBAL && data.hGlobal) {
        SIZE_T n = GlobalSize(data.hGlobal);
        if (known_size && expected <= n) n = (SIZE_T)expected;
        const unsigned char *p = n ? GlobalLock(data.hGlobal) : NULL;
        if (n && !p) error = ERROR_INVALID_DATA;
        for (SIZE_T at = 0; !error && at < n;) {
            if (plat_atomic_get(cancel)) { error = ERROR_CANCELLED; break; }
            DWORD chunk = (DWORD)(n - at < 65536 ? n - at : 65536);
            error = write_chunk(output, p + at, chunk);
            at += chunk;
        }
        if (p) GlobalUnlock(data.hGlobal);
        if (!error) *total = n;
    } else error = ERROR_INVALID_DATA;
    ReleaseStgMedium(&data);
    return error;
}
