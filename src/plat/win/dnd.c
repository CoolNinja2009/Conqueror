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

static uint32_t keys_of(DWORD ks) {
    return ((ks & MK_CONTROL) ? PLAT_DRAG_CTRL : 0) | ((ks & MK_SHIFT) ? PLAT_DRAG_SHIFT : 0) |
           ((ks & MK_ALT) ? PLAT_DRAG_ALT : 0);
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
    *effect = target->enter((PlatDragData *)data, keys_of(ks), c.x, c.y, *effect);
    if (helper) IDropTargetHelper_DragEnter(helper, main_hwnd, data, &p, *effect);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE dt_over(IDropTarget *self, DWORD ks, POINTL pt, DWORD *effect) {
    (void)self;
    POINT p = { pt.x, pt.y };
    POINT c = client_point(p);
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
    DWORD e = target->drop_at(keys_of(ks), c.x, c.y, *effect);
    if (helper) IDropTargetHelper_Drop(helper, data, &p, e);
    *effect = target->drop((PlatDragData *)data, e);
    return S_OK;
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

bool plat_dnd_button_down(void) {
    int vk = GetSystemMetrics(SM_SWAPBUTTON) ? VK_RBUTTON : VK_LBUTTON;
    return (GetAsyncKeyState(vk) & 0x8000) != 0;
}
