/* dnd.c: OLE drag and drop on Windows (plat_dnd.h).
 *
 * Dropping in: the window's OLE drop target (in place of SDL's, which only reports file names) passes each event to
 * the caller's PlatDropTarget. Windows draws the drag image and its label ("Move to Documents") through
 * IDropTargetHelper and the DROPDESCRIPTION format.
 *
 * Dragging out: SHDoDragDrop with the caller's data object. For entries that exist only when the drop target asks
 * for them (an archive's entries), a data object wraps the shell's own (SHCreateDataObject) and answers CF_HDROP
 * itself (delayed rendering). */
#define COBJMACROS
#include "win.h"

#include <ole2.h>
#include <shlobj.h>
#include <shellapi.h>
#include <stdlib.h>
#include <string.h>

#include "../plat_dnd.h"

static HWND main_hwnd;
static IDropTargetHelper *helper;
static const PlatDropTarget *target;

/* The pointer in the window's pixels (screen pixels before the window is found). */
static POINT client_point(POINT screen) {
    POINT p = screen;
    if (main_hwnd) ScreenToClient(main_hwnd, &p);
    return p;
}

/* The right button drags: Drop gets the keys after the release, so the last Enter or Over keeps it. */
static bool right_drag;

static uint32_t keys_of(DWORD ks) {
    return ((ks & MK_CONTROL) ? PLAT_DRAG_CTRL : 0) | ((ks & MK_SHIFT) ? PLAT_DRAG_SHIFT : 0) |
           ((ks & MK_ALT) ? PLAT_DRAG_ALT : 0) | ((ks & MK_RBUTTON) ? PLAT_DRAG_RIGHT : 0);
}

/* ---- data objects ------------------------------------------------------------------------------------------- */

static void set_dword(IDataObject *data, const wchar_t *format, DWORD value) {
    HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, sizeof(DWORD));
    if (!mem) return;
    *(DWORD *)GlobalLock(mem) = value;
    GlobalUnlock(mem);
    FORMATETC fe = { (CLIPFORMAT)RegisterClipboardFormatW(format), NULL, DVASPECT_CONTENT, -1, TYMED_HGLOBAL };
    STGMEDIUM sm = { .tymed = TYMED_HGLOBAL, .hGlobal = mem };
    if (FAILED(IDataObject_SetData(data, &fe, &sm, TRUE))) GlobalFree(mem);
}

void plat_dnd_describe(PlatDragData *data, PlatDropImage image, const PlatChar *message, const PlatChar *insert) {
    static CLIPFORMAT fmt;
    if (!fmt) fmt = (CLIPFORMAT)RegisterClipboardFormatW(CFSTR_DROPDESCRIPTION);
    HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, sizeof(DROPDESCRIPTION));
    if (!mem) return;
    DROPDESCRIPTION *d = GlobalLock(mem);
    d->type = (DROPIMAGETYPE)image;
    if (message) wcsncpy(d->szMessage, message, MAX_PATH - 1);
    if (insert) wcsncpy(d->szInsert, insert, MAX_PATH - 1);
    GlobalUnlock(mem);
    FORMATETC fe = { fmt, NULL, DVASPECT_CONTENT, -1, TYMED_HGLOBAL };
    STGMEDIUM sm = { .tymed = TYMED_HGLOBAL, .hGlobal = mem };
    if (FAILED(IDataObject_SetData((IDataObject *)data, &fe, &sm, TRUE))) GlobalFree(mem);
}

void plat_dnd_report_moved(PlatDragData *data) {
    set_dword((IDataObject *)data, CFSTR_PERFORMEDDROPEFFECT, DROPEFFECT_NONE);
    set_dword((IDataObject *)data, CFSTR_LOGICALPERFORMEDDROPEFFECT, DROPEFFECT_MOVE);
}

/* The paths of an HDROP block (as clip_hdrop_read in clip.c). */
static int hdrop_read(HGLOBAL hglobal, wchar_t ***out) {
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

/* A malloc'd copy of the data's text in this format, or NULL. */
static wchar_t *text_of(IDataObject *data, CLIPFORMAT fmt) {
    FORMATETC fe = { fmt, NULL, DVASPECT_CONTENT, -1, TYMED_HGLOBAL };
    STGMEDIUM sm;
    if (!fmt || FAILED(IDataObject_GetData(data, &fe, &sm))) return NULL;
    wchar_t *out = NULL;
    const wchar_t *src = GlobalLock(sm.hGlobal);
    if (src) {
        size_t cap = GlobalSize(sm.hGlobal) / sizeof(wchar_t), n = 0;
        while (n < cap && src[n]) n++;
        out = malloc((n + 1) * sizeof(wchar_t));
        if (out) {
            memcpy(out, src, n * sizeof(wchar_t));
            out[n] = 0;
        }
        GlobalUnlock(sm.hGlobal);
    }
    ReleaseStgMedium(&sm);
    return out;
}

PlatChar *plat_dnd_text(PlatDragData *data, bool *url) {
    IDataObject *d = (IDataObject *)data;
    *url = false;
    wchar_t *s = text_of(d, (CLIPFORMAT)RegisterClipboardFormatW(L"UniformResourceLocatorW"));
    if (s && s[0]) {
        *url = true;
        return s;
    }
    free(s);
    s = text_of(d, CF_UNICODETEXT);
    if (s && !s[0]) { free(s); s = NULL; }
    return s;
}

int plat_dnd_files(PlatDragData *data, PlatChar ***out) {
    *out = NULL;
    FORMATETC fe = { CF_HDROP, NULL, DVASPECT_CONTENT, -1, TYMED_HGLOBAL };
    STGMEDIUM sm;
    if (FAILED(IDataObject_GetData((IDataObject *)data, &fe, &sm))) return 0;
    int n = hdrop_read(sm.hGlobal, out);
    ReleaseStgMedium(&sm);
    return n;
}

/* ---- the drop target ---------------------------------------------------------------------------------------- */

static HRESULT STDMETHODCALLTYPE dt_query(IDropTarget *self, REFIID riid, void **out) {
    if (IsEqualIID(riid, &IID_IUnknown) || IsEqualIID(riid, &IID_IDropTarget)) {
        *out = self;
        return S_OK;
    }
    *out = NULL;
    return E_NOINTERFACE;
}
static ULONG STDMETHODCALLTYPE dt_addref(IDropTarget *self) { (void)self; return 2; }   /* lives as long as the app */
static ULONG STDMETHODCALLTYPE dt_release(IDropTarget *self) { (void)self; return 1; }

static HRESULT STDMETHODCALLTYPE dt_enter(IDropTarget *self, IDataObject *data, DWORD ks, POINTL pt, DWORD *effect) {
    (void)self;
    POINT p = { pt.x, pt.y };
    POINT c = client_point(p);
    right_drag = (ks & MK_RBUTTON) != 0;
    *effect = target->enter((PlatDragData *)data, keys_of(ks), c.x, c.y, *effect);
    if (helper) IDropTargetHelper_DragEnter(helper, main_hwnd, data, &p, *effect);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE dt_over(IDropTarget *self, DWORD ks, POINTL pt, DWORD *effect) {
    (void)self;
    POINT p = { pt.x, pt.y };
    POINT c = client_point(p);
    right_drag = (ks & MK_RBUTTON) != 0;
    *effect = target->over(keys_of(ks), c.x, c.y, *effect);
    if (helper) IDropTargetHelper_DragOver(helper, &p, *effect);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE dt_leave(IDropTarget *self) {
    (void)self;
    if (helper) IDropTargetHelper_DragLeave(helper);
    target->leave();
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE dt_drop(IDropTarget *self, IDataObject *data, DWORD ks, POINTL pt, DWORD *effect) {
    (void)self;
    POINT p = { pt.x, pt.y };
    POINT c = client_point(p);
    DWORD e = target->drop_at(keys_of(ks) | (right_drag ? PLAT_DRAG_RIGHT : 0), c.x, c.y, *effect);
    right_drag = false;
    if (helper) IDropTargetHelper_Drop(helper, data, &p, e);
    *effect = target->drop((PlatDragData *)data, e);
    return S_OK;
}

uint32_t plat_dnd_choose(int x, int y, uint32_t allowed, uint32_t preferred, const PlatChar *const labels[4]) {
    HMENU m = CreatePopupMenu();
    if (!m || !main_hwnd) { if (m) DestroyMenu(m); return PLAT_DROP_NONE; }
    static const UINT effects[3] = { DROPEFFECT_MOVE, DROPEFFECT_COPY, DROPEFFECT_LINK };
    for (int i = 0; i < 3; i++)
        if (allowed & effects[i]) AppendMenuW(m, MF_STRING, effects[i], labels[i]);
    AppendMenuW(m, MF_SEPARATOR, 0, NULL);
    AppendMenuW(m, MF_STRING, 0x100, labels[3]);
    if (preferred & allowed) SetMenuDefaultItem(m, preferred, FALSE);
    POINT p = { x, y };
    ClientToScreen(main_hwnd, &p);
    UINT chosen = (UINT)TrackPopupMenuEx(m, TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_NONOTIFY, p.x, p.y, main_hwnd, NULL);
    DestroyMenu(m);
    return chosen == 0x100 ? PLAT_DROP_NONE : (uint32_t)chosen;
}

static IDropTargetVtbl dt_vtbl = { dt_query, dt_addref, dt_release, dt_enter, dt_over, dt_leave, dt_drop };
static IDropTarget drop_target = { &dt_vtbl };

static BOOL CALLBACK find_window(HWND w, LPARAM out) {
    if (!IsWindowVisible(w) || GetWindow(w, GW_OWNER)) return TRUE;
    *(HWND *)out = w;
    return FALSE;
}

bool plat_dnd_register(const PlatDropTarget *t) {
    HWND w = NULL;
    EnumThreadWindows(GetCurrentThreadId(), find_window, (LPARAM)&w);
    if (!w) return false;
    main_hwnd = w;
    target = t;
    wchar_t cls[64] = L"";
    GetClassNameW(w, cls, 64);
    if (t->log) t->log("window %p class %ls", (void *)w, cls);
    RevokeDragDrop(w);          /* SDL's own, which only passes file names on */
    bool registered = SUCCEEDED(RegisterDragDrop(w, &drop_target));
    if (!helper)
        CoCreateInstance(&CLSID_DragDropHelper, NULL, CLSCTX_INPROC_SERVER, &IID_IDropTargetHelper, (void **)&helper);
    return registered;
}

/* ---- files made when the drop target asks ------------------------------------------------------------------- */

/* A data object that wraps the shell's own (SHCreateDataObject), which keeps what Windows sets on it during the drag
 * (the drag image, the drop description). CF_HDROP is answered here: the first request makes the files. The
 * object owns the context, so a target that keeps the object after the drag still finds it. */
typedef struct LazyData {
    IDataObject iface;
    LONG refs;
    IDataObject *inner;
    PlatDragFilesFn files;
    PlatDragEndFn end;
    void *ctx;
} LazyData;

#define LD(self) ((LazyData *)(self))

static HRESULT STDMETHODCALLTYPE ld_query(IDataObject *self, REFIID riid, void **out) {
    if (IsEqualIID(riid, &IID_IUnknown) || IsEqualIID(riid, &IID_IDataObject)) {
        *out = self;
        InterlockedIncrement(&LD(self)->refs);
        return S_OK;
    }
    *out = NULL;
    return E_NOINTERFACE;   /* not the inner object's async interface: the copy must ask through GetData */
}
static ULONG STDMETHODCALLTYPE ld_addref(IDataObject *self) { return (ULONG)InterlockedIncrement(&LD(self)->refs); }
static ULONG STDMETHODCALLTYPE ld_release(IDataObject *self) {
    LONG n = InterlockedDecrement(&LD(self)->refs);
    if (n == 0) {
        IDataObject_Release(LD(self)->inner);
        LD(self)->end(LD(self)->ctx);
        free(self);
    }
    return (ULONG)n;
}

static bool is_hdrop(const FORMATETC *fe) {
    return fe && fe->cfFormat == CF_HDROP && (fe->tymed & TYMED_HGLOBAL) && fe->dwAspect == DVASPECT_CONTENT;
}

/* A DROPFILES block with wide paths, ended by an empty one. */
static HGLOBAL hdrop_of(const wchar_t *const *paths, int n) {
    size_t chars = 1;
    for (int i = 0; i < n; i++) chars += wcslen(paths[i]) + 1;
    HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, sizeof(DROPFILES) + chars * sizeof(wchar_t));
    DROPFILES *df = mem ? GlobalLock(mem) : NULL;
    if (!df) { if (mem) GlobalFree(mem); return NULL; }
    df->pFiles = sizeof(DROPFILES);
    df->fWide = TRUE;
    wchar_t *at = (wchar_t *)(df + 1);
    for (int i = 0; i < n; i++) {
        size_t k = wcslen(paths[i]) + 1;
        memcpy(at, paths[i], k * sizeof(wchar_t));
        at += k;
    }
    GlobalUnlock(mem);
    return mem;
}

static HRESULT STDMETHODCALLTYPE ld_get(IDataObject *self, FORMATETC *fe, STGMEDIUM *sm) {
    if (!is_hdrop(fe)) return IDataObject_GetData(LD(self)->inner, fe, sm);
    const wchar_t *const *paths;
    int n = LD(self)->files(LD(self)->ctx, &paths);
    if (!n) return E_FAIL;
    HGLOBAL mem = hdrop_of(paths, n);
    if (!mem) return E_OUTOFMEMORY;
    memset(sm, 0, sizeof *sm);
    sm->tymed = TYMED_HGLOBAL;
    sm->hGlobal = mem;
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE ld_get_here(IDataObject *self, FORMATETC *fe, STGMEDIUM *sm) {
    if (is_hdrop(fe)) return DATA_E_FORMATETC;
    return IDataObject_GetDataHere(LD(self)->inner, fe, sm);
}
static HRESULT STDMETHODCALLTYPE ld_query_get(IDataObject *self, FORMATETC *fe) {
    if (is_hdrop(fe)) return S_OK;
    return IDataObject_QueryGetData(LD(self)->inner, fe);
}
static HRESULT STDMETHODCALLTYPE ld_canonical(IDataObject *self, FORMATETC *in, FORMATETC *out) {
    return IDataObject_GetCanonicalFormatEtc(LD(self)->inner, in, out);
}
static HRESULT STDMETHODCALLTYPE ld_set(IDataObject *self, FORMATETC *fe, STGMEDIUM *sm, BOOL release) {
    if (is_hdrop(fe)) return E_NOTIMPL;
    return IDataObject_SetData(LD(self)->inner, fe, sm, release);
}
static HRESULT STDMETHODCALLTYPE ld_enum(IDataObject *self, DWORD dir, IEnumFORMATETC **out) {
    return IDataObject_EnumFormatEtc(LD(self)->inner, dir, out);   /* the inner object holds a CF_HDROP stand-in */
}
static HRESULT STDMETHODCALLTYPE ld_advise(IDataObject *self, FORMATETC *fe, DWORD f, IAdviseSink *s, DWORD *c) {
    (void)self; (void)fe; (void)f; (void)s; (void)c;
    return OLE_E_ADVISENOTSUPPORTED;
}
static HRESULT STDMETHODCALLTYPE ld_unadvise(IDataObject *self, DWORD c) { (void)self; (void)c; return OLE_E_ADVISENOTSUPPORTED; }
static HRESULT STDMETHODCALLTYPE ld_enum_advise(IDataObject *self, IEnumSTATDATA **out) {
    (void)self;
    *out = NULL;
    return OLE_E_ADVISENOTSUPPORTED;
}

static IDataObjectVtbl ld_vtbl = { ld_query, ld_addref, ld_release, ld_get, ld_get_here, ld_query_get, ld_canonical,
                                   ld_set, ld_enum, ld_advise, ld_unadvise, ld_enum_advise };

PlatDragData *plat_dnd_lazy_files(PlatDragFilesFn files, PlatDragEndFn end, void *ctx) {
    LazyData *o = calloc(1, sizeof *o);
    if (!o || FAILED(SHCreateDataObject(NULL, 0, NULL, NULL, &IID_IDataObject, (void **)&o->inner))) {
        free(o);
        end(ctx);
        return NULL;
    }
    o->iface.lpVtbl = &ld_vtbl;
    o->refs = 1;
    o->files = files;
    o->end = end;
    o->ctx = ctx;
    const wchar_t *none = L"";
    HGLOBAL stand_in = hdrop_of(&none, 0);   /* so the format list names files; never handed out */
    FORMATETC fe = { CF_HDROP, NULL, DVASPECT_CONTENT, -1, TYMED_HGLOBAL };
    STGMEDIUM sm = { .tymed = TYMED_HGLOBAL, .hGlobal = stand_in };
    if (stand_in && FAILED(IDataObject_SetData(o->inner, &fe, &sm, TRUE))) GlobalFree(stand_in);
    set_dword(&o->iface, CFSTR_PREFERREDDROPEFFECT, DROPEFFECT_COPY);
    return (PlatDragData *)&o->iface;
}

/* ---- dragging out ------------------------------------------------------------------------------------------- */

uint32_t plat_dnd_drag_out(PlatDragData *data, uint32_t allowed) {
    IDataObject *obj = (IDataObject *)data;
    DWORD done = DROPEFFECT_NONE;
    SHDoDragDrop(main_hwnd, obj, NULL, allowed, &done);
    IDataObject_Release(obj);
    return done;
}

void plat_dnd_end_button(void) {
    POINT p;
    GetCursorPos(&p);
    ScreenToClient(main_hwnd, &p);
    PostMessageW(main_hwnd, WM_LBUTTONUP, 0, MAKELPARAM(p.x, p.y));
}

void plat_dnd_cursor(int *x, int *y) {
    POINT sp;
    GetCursorPos(&sp);
    POINT p = client_point(sp);
    *x = p.x;
    *y = p.y;
}

bool plat_dnd_right_down(void) {
    int vk = GetSystemMetrics(SM_SWAPBUTTON) ? VK_LBUTTON : VK_RBUTTON;
    return (GetAsyncKeyState(vk) & 0x8000) != 0;
}

bool plat_dnd_button_down(void) {
    int vk = GetSystemMetrics(SM_SWAPBUTTON) ? VK_RBUTTON : VK_LBUTTON;
    return (GetAsyncKeyState(vk) & 0x8000) != 0;
}

static bool of_this_app(HWND w) {
    DWORD pid = 0;
    GetWindowThreadProcessId(w, &pid);
    return pid == GetCurrentProcessId();
}

/* The keys come first: Windows gives the mouse to a drag that starts before the other window opens. */
bool plat_dnd_elsewhere(void) {
    if (!main_hwnd) return false;
    if ((GetAsyncKeyState(VK_LWIN) | GetAsyncKeyState(VK_RWIN)) & 0x8000) return true;
    if ((GetAsyncKeyState(VK_MENU) & 0x8000) && (GetAsyncKeyState(VK_TAB) & 0x8000)) return true;
    HWND front = GetForegroundWindow();     /* none for a moment while the front changes */
    if (front && !of_this_app(front)) return true;
    POINT p;
    if (!GetCursorPos(&p)) return false;
    HWND at = WindowFromPoint(p);           /* a preview of a helper process is a child of a window of this app: look at the root */
    if (at) at = GetAncestor(at, GA_ROOT);
    return at && !of_this_app(at);
}

/* ---- tabs between windows ------------------------------------------------------------------------------------- */

/* A tab travels as a token in the "Conqueror.Tab" format: the source puts the tab in the saved session under the
 * token, and the window that takes the drop loads it from there. The drag image is a small card with the tab's
 * title, drawn here with GDI. */

static CLIPFORMAT tab_format(void) {
    static CLIPFORMAT f;
    if (!f) f = (CLIPFORMAT)RegisterClipboardFormatW(L"Conqueror.Tab");
    return f;
}

/* A card of w x h pixels: a rounded surface with a hairline, and the title. Premultiplied BGRA, top row first. */
static HBITMAP tab_card(const wchar_t *title, bool dark, float k, int *w_out, int *h_out) {
    int w = (int)(220 * k), h = (int)(36 * k), rad = (int)(8 * k);
    BITMAPINFO bi = { .bmiHeader = { sizeof(BITMAPINFOHEADER), w, -h, 1, 32, BI_RGB } };
    void *bits = NULL;
    HDC dc = CreateCompatibleDC(NULL);
    HBITMAP bmp = dc ? CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, NULL, 0) : NULL;
    if (!bmp) { if (dc) DeleteDC(dc); return NULL; }
    HGDIOBJ old = SelectObject(dc, bmp);
    COLORREF bg = dark ? RGB(43, 43, 46) : RGB(250, 250, 250), fg = dark ? RGB(240, 240, 240) : RGB(26, 26, 26);
    COLORREF line = dark ? RGB(80, 80, 86) : RGB(205, 205, 210);
    HBRUSH b = CreateSolidBrush(bg);
    HPEN pen = CreatePen(PS_SOLID, 1, line);
    HGDIOBJ ob = SelectObject(dc, b), op = SelectObject(dc, pen);
    RoundRect(dc, 0, 0, w, h, rad * 2, rad * 2);
    SelectObject(dc, ob);
    SelectObject(dc, op);
    DeleteObject(b);
    DeleteObject(pen);
    HFONT font = CreateFontW(-(int)(13 * k), 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, ANTIALIASED_QUALITY,
                             0, L"Segoe UI");
    HGDIOBJ of = SelectObject(dc, font);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, fg);
    RECT tr = { (int)(14 * k), 0, w - (int)(12 * k), h };
    DrawTextW(dc, title, -1, &tr, DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX);
    SelectObject(dc, of);
    DeleteObject(font);
    GdiFlush();
    /* GDI leaves alpha at 0: the card is opaque, the corners outside it stay clear */
    uint32_t *px = bits;
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            int cx = x < rad ? rad - x : x >= w - rad ? x - (w - rad - 1) : 0;
            int cy = y < rad ? rad - y : y >= h - rad ? y - (h - rad - 1) : 0;
            bool inside = cx * cx + cy * cy <= rad * rad;
            uint32_t *p = &px[y * w + x];
            *p = inside ? *p | 0xFF000000u : 0;
        }
    SelectObject(dc, old);
    DeleteDC(dc);
    *w_out = w;
    *h_out = h;
    return bmp;
}

PlatDragData *plat_dnd_tab_data(const char *token, const PlatChar *title, bool dark) {
    IDataObject *obj = NULL;
    if (FAILED(SHCreateDataObject(NULL, 0, NULL, NULL, &IID_IDataObject, (void **)&obj))) return NULL;
    size_t n = strlen(token) + 1;
    HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, n);
    if (!mem) { IDataObject_Release(obj); return NULL; }
    memcpy(GlobalLock(mem), token, n);
    GlobalUnlock(mem);
    FORMATETC fe = { tab_format(), NULL, DVASPECT_CONTENT, -1, TYMED_HGLOBAL };
    STGMEDIUM sm = { .tymed = TYMED_HGLOBAL, .hGlobal = mem };
    if (FAILED(IDataObject_SetData(obj, &fe, &sm, TRUE))) { GlobalFree(mem); IDataObject_Release(obj); return NULL; }
    set_dword(obj, CFSTR_PREFERREDDROPEFFECT, DROPEFFECT_MOVE);
    IDragSourceHelper *src = NULL;
    if (SUCCEEDED(CoCreateInstance(&CLSID_DragDropHelper, NULL, CLSCTX_INPROC_SERVER, &IID_IDragSourceHelper,
                                   (void **)&src))) {
        float k = main_hwnd ? (float)GetDpiForWindow(main_hwnd) / 96.0f : 1.0f;
        int w = 0, h = 0;
        HBITMAP bmp = tab_card(title ? title : L"", dark, k > 0 ? k : 1.0f, &w, &h);
        if (bmp) {
            SHDRAGIMAGE img = { { w, h }, { (LONG)(24 * k), h / 2 }, bmp, CLR_NONE };
            if (FAILED(IDragSourceHelper_InitializeFromBitmap(src, &img, obj))) DeleteObject(bmp);   /* else it owns it */
        }
        IDragSourceHelper_Release(src);
    }
    return (PlatDragData *)obj;
}

bool plat_dnd_tab_token(PlatDragData *data, char *out, int cap) {
    out[0] = 0;
    FORMATETC fe = { tab_format(), NULL, DVASPECT_CONTENT, -1, TYMED_HGLOBAL };
    STGMEDIUM sm;
    if (FAILED(IDataObject_GetData((IDataObject *)data, &fe, &sm))) return false;
    const char *p = GlobalLock(sm.hGlobal);
    SIZE_T size = GlobalSize(sm.hGlobal);
    if (p && size > 0) {
        int n = 0;
        while (n < cap - 1 && (SIZE_T)n < size && p[n]) { out[n] = p[n]; n++; }
        out[n] = 0;
    }
    if (p) GlobalUnlock(sm.hGlobal);
    ReleaseStgMedium(&sm);
    return out[0] != 0;
}

/* The drop source: as the system's default, but it records whether the user stopped the drag (Esc), so a release
 * over nothing and a stop are not the same. */
static bool tab_cancelled;
static HRESULT STDMETHODCALLTYPE ds_query(IDropSource *self, REFIID riid, void **out) {
    if (IsEqualIID(riid, &IID_IUnknown) || IsEqualIID(riid, &IID_IDropSource)) { *out = self; return S_OK; }
    *out = NULL;
    return E_NOINTERFACE;
}
static ULONG STDMETHODCALLTYPE ds_addref(IDropSource *self) { (void)self; return 2; }
static ULONG STDMETHODCALLTYPE ds_release(IDropSource *self) { (void)self; return 1; }
static HRESULT STDMETHODCALLTYPE ds_continue(IDropSource *self, BOOL escape, DWORD ks) {
    (void)self;
    DWORD button = GetSystemMetrics(SM_SWAPBUTTON) ? MK_RBUTTON : MK_LBUTTON;
    if (escape || (ks & (button == MK_LBUTTON ? MK_RBUTTON : MK_LBUTTON))) { tab_cancelled = true; return DRAGDROP_S_CANCEL; }
    if (!(ks & button)) return DRAGDROP_S_DROP;
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE ds_feedback(IDropSource *self, DWORD effect) {
    (void)self; (void)effect;
    return DRAGDROP_S_USEDEFAULTCURSORS;
}
static IDropSourceVtbl ds_vtbl = { ds_query, ds_addref, ds_release, ds_continue, ds_feedback };
static IDropSource tab_source = { &ds_vtbl };

uint32_t plat_dnd_drag_tab(PlatDragData *data, bool *cancelled) {
    IDataObject *obj = (IDataObject *)data;
    DWORD done = DROPEFFECT_NONE;
    tab_cancelled = false;
    SHDoDragDrop(main_hwnd, obj, &tab_source, DROPEFFECT_MOVE, &done);
    IDataObject_Release(obj);
    *cancelled = tab_cancelled;
    return done;
}
