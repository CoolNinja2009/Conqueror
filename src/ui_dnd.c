/* ui_dnd.c: drag and drop, the way Explorer does it.
 *
 * Dropping in: the window's OLE drop target (replacing SDL's, which only reports file names) reads CF_HDROP from
 * whatever is dragged over it, finds the folder under the pointer among the zones the UI registered last frame
 * (folder rows and tiles, the list's own folder, pinned folders and drives), and offers Explorer's effect: a move on
 * the same drive, a copy to another, Ctrl copies and Shift moves. Windows draws the drag image and its label
 * ("Move to Documents") through IDropTargetHelper. The drop itself runs through ui_xfer_drop next frame, so it
 * gets the same checks, conflict question, transfer panel and Undo as Paste. A move is done here, so the source is
 * told nothing was left for it to delete (an optimized move).
 *
 * Dragging out: dragging the selection inside the window is drawn by Bare (the highlight and a label at the
 * pointer). Once the pointer leaves the window, the drag goes on in Windows's own loop (SHDoDragDrop) with the
 * shell's data object for the items, so Explorer, the desktop and other apps take them as they would Explorer's.
 *
 * Entries of an archive tab can only be copied. Dropped on a folder in the window, they go through the archive's
 * extract job. Dragged out, they travel in a data object that offers files (CF_HDROP) but extracts them into a
 * temporary folder only when the drop target asks for them (delayed rendering). */
#define COBJMACROS
#include <windows.h>
#include "app.h"
#include <ole2.h>
#include <shlobj.h>
#include <shellapi.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "clip.h"
#include "ops.h"

/* CONQUEROR_DND_LOG=file: what the drag code decides, for finding out why a drag went wrong. */
void ui_dnd_log(const char *fmt, ...) {
    static FILE *f;
    static bool tried;
    if (!tried) {
        tried = true;
        const char *p = getenv("CONQUEROR_DND_LOG");
        if (p && p[0]) f = fopen(p, "w");
    }
    if (!f) return;
    va_list ap;
    va_start(ap, fmt);
    vfprintf(f, fmt, ap);
    va_end(ap);
    fputc('\n', f);
    fflush(f);
}

/* ---- zones -------------------------------------------------------------------------------------------------- */

#define ZONES 384

typedef struct Zone {
    BareId id;
    BareRect r;
    wchar_t *dir;                 /* folder, or executable when execute is true */
    bool execute;
} Zone;

static Zone zones[2][ZONES];
static int zone_n[2];
static int zw;                  /* the set this frame writes; the other is the last complete one */
static bool zw_dirty;
static BareRect clip_r;
static bool clipping;

static void zones_publish(void) {
    if (!zw_dirty) return;
    int old = zw ^ 1;
    for (int i = 0; i < zone_n[old]; i++) free(zones[old][i].dir);
    zone_n[old] = 0;
    zw = old;                   /* what was written is now the complete set */
    zw_dirty = false;
}

void ui_dnd_clip(BareRect r) { clip_r = r; clipping = true; }
void ui_dnd_unclip(void) { clipping = false; }

static void add_zone(BareId id, BareRect r, const wchar_t *dir, bool execute) {
    if (!dir || !dir[0] || r.w <= 0 || r.h <= 0) return;
    if (clipping) {
        float x0 = r.x > clip_r.x ? r.x : clip_r.x, y0 = r.y > clip_r.y ? r.y : clip_r.y;
        float x1 = r.x + r.w < clip_r.x + clip_r.w ? r.x + r.w : clip_r.x + clip_r.w;
        float y1 = r.y + r.h < clip_r.y + clip_r.h ? r.y + r.h : clip_r.y + clip_r.h;
        if (x1 <= x0 || y1 <= y0) return;
        r = (BareRect){ x0, y0, x1 - x0, y1 - y0 };
    }
    int w = zw;
    if (!zw_dirty) {            /* first zone of a new frame: start the set afresh */
        for (int i = 0; i < zone_n[w]; i++) free(zones[w][i].dir);
        zone_n[w] = 0;
        zw_dirty = true;
    }
    if (zone_n[w] >= ZONES) return;
    wchar_t *d = w_dup(dir);
    if (!d) return;
    zones[w][zone_n[w]++] = (Zone){ id, r, d, execute };
}

void ui_dnd_zone(BareId id, BareRect r, const wchar_t *dir) { add_zone(id, r, dir, false); }
void ui_dnd_exec_zone(BareId id, BareRect r, const wchar_t *path) { add_zone(id, r, path, true); }

/* The last zone registered that holds the point: rows come after the list behind them. */
static const Zone *zone_at(float x, float y) {
    int set = zw ^ 1;
    for (int i = zone_n[set] - 1; i >= 0; i--) {
        const Zone *z = &zones[set][i];
        if (x >= z->r.x && y >= z->r.y && x < z->r.x + z->r.w && y < z->r.y + z->r.h) return z;
    }
    return NULL;
}

/* ---- the drag under way --------------------------------------------------------------------------------------- */

static struct {
    bool active;                /* something is being dragged over us, or ours is being dragged */
    bool internal;              /* ours, drawn by Bare (the pointer is still in the window) */
    bool ours;                  /* ours, in Windows's loop */
    bool to_ole;                /* ours left the window: hand it to Windows after this frame */
    wchar_t **paths;
    int count;
    DWORD allowed;              /* what the source allows */
    BareId hot;
    wchar_t hot_dir[ADDR_MAX];
    bool hot_execute;
    DWORD effect;               /* what a drop now would do */
    int refusal;                /* why nothing would: 0, or REFUSE_* */
    BareVec2 at;                /* the pointer, logical window coordinates */
    bool from_arc;              /* entries of an archive tab are dragged (copy only) ... */
    Tab *arc_tab;               /* ... from this tab ... */
    ArcDrag *arc;               /* ... and extracted when they are dropped (the data object owns it once out) */
} D;

enum { REFUSE_NONE = 0, REFUSE_ITSELF, REFUSE_HERE, REFUSE_LINK, REFUSE_ARCHIVE };

/* A drop that arrived: done next frame through ui_xfer_drop. */
static struct {
    bool waiting;
    wchar_t **paths;
    int count;
    bool move;
    bool execute;
    Tab *arc_tab;               /* archive entries: extracted into dir */
    wchar_t dir[ADDR_MAX];
} P;

static int swallow;             /* frames left in which a click is the end of a drag */

static HWND main_hwnd;
static bool registered;
static IDropTargetHelper *helper;

static void free_paths(wchar_t **p, int n) {
    for (int i = 0; p && i < n; i++) free(p[i]);
    free(p);
}

static void drag_clear(void) {
    free_paths(D.paths, D.count);
    ui_arc_drag_end(D.arc);
    memset(&D, 0, sizeof D);
}

bool ui_dnd_active(void) { return D.internal || D.ours; }
bool ui_dnd_swallow(void) { return swallow > 0 || D.internal; }
bool ui_dnd_hot(BareId id) { return D.active && D.hot == id && D.effect != DROPEFFECT_NONE; }

static bool same_volume(const wchar_t *a, const wchar_t *b) {
    wchar_t va[MAX_PATH], vb[MAX_PATH];
    if (!GetVolumePathNameW(a, va, MAX_PATH) || !GetVolumePathNameW(b, vb, MAX_PATH)) return false;
    return _wcsicmp(va, vb) == 0;
}

static bool parent_is(const wchar_t *path, const wchar_t *dir) {
    wchar_t parent[ADDR_MAX];
    if (!path_parent(path, parent, ADDR_MAX)) return false;
    size_t na = wcslen(parent), nb = wcslen(dir);
    while (na > 3 && parent[na - 1] == L'\\') na--;
    while (nb > 3 && dir[nb - 1] == L'\\') nb--;
    return na == nb && !_wcsnicmp(parent, dir, na);
}

/* Explorer's rule: Ctrl copies, Shift moves, Alt (or Ctrl+Shift) would make shortcuts, which Conqueror doesn't;
 * otherwise a move on the same drive and a copy to another. Only what the source allows. */
static DWORD decide(const wchar_t *dir, bool ctrl, bool shift, bool alt) {
    D.refusal = REFUSE_NONE;
    if (!dir || !D.count) return DROPEFFECT_NONE;
    if (alt || (ctrl && shift)) { D.refusal = REFUSE_LINK; return DROPEFFECT_NONE; }
    if (D.from_arc) {   /* archive entries: extracted to a folder, never into an archive */
        if (ui_arc_in_archive(dir)) { D.refusal = REFUSE_ARCHIVE; return DROPEFFECT_NONE; }
        return DROPEFFECT_COPY;
    }
    for (int i = 0; i < D.count; i++)
        if (ops_inside(dir, D.paths[i])) { D.refusal = REFUSE_ITSELF; return DROPEFFECT_NONE; }
    if (ui_arc_in_archive(dir)) return D.allowed & DROPEFFECT_COPY;   /* adding to an archive copies */
    DWORD e = ctrl ? DROPEFFECT_COPY : shift ? DROPEFFECT_MOVE
            : same_volume(D.paths[0], dir) ? DROPEFFECT_MOVE : DROPEFFECT_COPY;
    if (!(D.allowed & e)) e = (D.allowed & DROPEFFECT_COPY) ? DROPEFFECT_COPY
                           : (D.allowed & DROPEFFECT_MOVE) ? DROPEFFECT_MOVE : DROPEFFECT_NONE;
    if (e == DROPEFFECT_MOVE) {
        bool all_here = true;
        for (int i = 0; i < D.count && all_here; i++) all_here = parent_is(D.paths[i], dir);
        if (all_here) { D.refusal = REFUSE_HERE; return DROPEFFECT_NONE; }
    }
    return e;
}

static void dir_name(const wchar_t *dir, char *out, int cap) {
    if (path_is_root(dir)) u8_from_w(out, cap, dir, -1);
    else u8_from_w(out, cap, path_leaf(dir), -1);
}

/* ShellExecuteEx gives .exe, .com, .bat and .cmd their ordinary Windows launch behavior.
 * Quote each source as one command-line argument; a trailing slash needs doubling. */
static void open_with_drop(const wchar_t *program, wchar_t *const *paths, int count) {
    enum { LIMIT = 32767 };
    wchar_t *args = calloc(LIMIT, sizeof *args);
    if (!args) { app_toast("Couldn't prepare the files for this program."); return; }
    size_t at = 0;
    for (int i = 0; i < count; i++) {
        const wchar_t *p = paths[i];
        size_t n = wcslen(p), trailing = 0;
        while (trailing < n && p[n - trailing - 1] == L'\\') trailing++;
        if (at + n + trailing + 4 >= LIMIT) {
            free(args);
            app_toast("Too many paths for one program launch.");
            return;
        }
        if (i) args[at++] = L' ';
        args[at++] = L'"';
        memcpy(args + at, p, n * sizeof *p);
        at += n;
        for (size_t k = 0; k < trailing; k++) args[at++] = L'\\';
        args[at++] = L'"';
    }
    wchar_t workdir[ADDR_MAX];
    bool has_dir = path_parent(program, workdir, countof(workdir));
    SHELLEXECUTEINFOW sei = { sizeof sei };
    sei.fMask = SEE_MASK_NOASYNC | SEE_MASK_FLAG_NO_UI;
    sei.lpVerb = L"open";
    sei.lpFile = program;
    sei.lpParameters = args;
    sei.lpDirectory = has_dir ? workdir : NULL;
    sei.nShow = SW_SHOWNORMAL;
    if (!ShellExecuteExW(&sei)) app_toast("Couldn't open these files with the program (Windows error %lu).", GetLastError());
    free(args);
}

/* Where the pointer is over the window now, in logical pixels. */
static BareVec2 pointer_at(POINT screen) {
    POINT p = screen;
    if (main_hwnd) ScreenToClient(main_hwnd, &p);
    float k = bare_pixel_scale();
    if (k <= 0) k = 1;
    return (BareVec2){ (float)p.x / k, (float)p.y / k };
}

static void retarget(BareVec2 at, bool ctrl, bool shift, bool alt) {
    D.at = at;
    const Zone *z = zone_at(at.x, at.y);
    BareId was = D.hot;
    DWORD was_e = D.effect;
    if (z) {
        D.hot = z->id;
        wcsncpy(D.hot_dir, z->dir, ADDR_MAX - 1);
        D.hot_dir[ADDR_MAX - 1] = 0;
        D.hot_execute = z->execute;
        D.refusal = REFUSE_NONE;
        D.effect = z->execute && D.from_arc ? DROPEFFECT_NONE
                 : z->execute ? ((D.allowed & DROPEFFECT_LINK) ? DROPEFFECT_LINK :
                                (D.allowed & DROPEFFECT_COPY) ? DROPEFFECT_COPY : DROPEFFECT_NONE)
                              : decide(D.hot_dir, ctrl, shift, alt);
    } else {
        D.hot = 0;
        D.hot_dir[0] = 0;
        D.hot_execute = false;
        D.effect = DROPEFFECT_NONE;
        D.refusal = REFUSE_NONE;
    }
    if (was != D.hot || was_e != D.effect) bare_wake();
}

/* The label Windows shows under the drag image: "Move to %1" with the folder's name. */
static void describe(IDataObject *data) {
    static CLIPFORMAT fmt;
    if (!fmt) fmt = (CLIPFORMAT)RegisterClipboardFormatW(CFSTR_DROPDESCRIPTION);
    HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, sizeof(DROPDESCRIPTION));
    if (!mem) return;
    DROPDESCRIPTION *d = GlobalLock(mem);
    if (D.effect != DROPEFFECT_NONE) {
        d->type = D.hot_execute ? DROPIMAGE_LINK : D.effect == DROPEFFECT_MOVE ? DROPIMAGE_MOVE : DROPIMAGE_COPY;
        wcscpy(d->szMessage, D.hot_execute ? L"Open with %1" : D.effect == DROPEFFECT_MOVE ? L"Move to %1" : L"Copy to %1");
        const wchar_t *name = path_is_root(D.hot_dir) ? D.hot_dir : path_leaf(D.hot_dir);
        wcsncpy(d->szInsert, name, MAX_PATH - 1);
    } else if (D.refusal == REFUSE_ITSELF) {
        d->type = DROPIMAGE_NONE;
        wcscpy(d->szMessage, L"Can't go inside itself");
    } else {
        d->type = D.hot ? DROPIMAGE_NONE : DROPIMAGE_INVALID;
    }
    GlobalUnlock(mem);
    FORMATETC fe = { fmt, NULL, DVASPECT_CONTENT, -1, TYMED_HGLOBAL };
    STGMEDIUM sm = { .tymed = TYMED_HGLOBAL, .hGlobal = mem };
    if (FAILED(IDataObject_SetData(data, &fe, &sm, TRUE))) GlobalFree(mem);
}

static void set_dword(IDataObject *data, const wchar_t *format, DWORD value) {
    HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, sizeof(DWORD));
    if (!mem) return;
    *(DWORD *)GlobalLock(mem) = value;
    GlobalUnlock(mem);
    FORMATETC fe = { (CLIPFORMAT)RegisterClipboardFormatW(format), NULL, DVASPECT_CONTENT, -1, TYMED_HGLOBAL };
    STGMEDIUM sm = { .tymed = TYMED_HGLOBAL, .hGlobal = mem };
    if (FAILED(IDataObject_SetData(data, &fe, &sm, TRUE))) GlobalFree(mem);
}

static int read_files(IDataObject *data, wchar_t ***out) {
    *out = NULL;
    FORMATETC fe = { CF_HDROP, NULL, DVASPECT_CONTENT, -1, TYMED_HGLOBAL };
    STGMEDIUM sm;
    if (FAILED(IDataObject_GetData(data, &fe, &sm))) return 0;
    int n = clip_hdrop_read(sm.hGlobal, out);
    ReleaseStgMedium(&sm);
    return n;
}

/* ---- the drop target ---------------------------------------------------------------------------------------------- */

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

static void keys_of(DWORD ks, bool *ctrl, bool *shift, bool *alt) {
    *ctrl = (ks & MK_CONTROL) != 0;
    *shift = (ks & MK_SHIFT) != 0;
    *alt = (ks & MK_ALT) != 0;
}

static HRESULT STDMETHODCALLTYPE dt_enter(IDropTarget *self, IDataObject *data, DWORD ks, POINTL pt, DWORD *effect) {
    (void)self;
    if (!D.ours) {
        drag_clear();
        D.count = read_files(data, &D.paths);
    }
    D.active = D.count > 0;
    D.allowed = *effect;
    bool c, s, a;
    keys_of(ks, &c, &s, &a);
    POINT p = { pt.x, pt.y };
    if (D.active) retarget(pointer_at(p), c, s, a);
    *effect = D.active ? D.effect : DROPEFFECT_NONE;
    if (D.active) describe(data);
    if (helper) IDropTargetHelper_DragEnter(helper, main_hwnd, data, &p, *effect);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE dt_over(IDropTarget *self, DWORD ks, POINTL pt, DWORD *effect) {
    (void)self;
    POINT p = { pt.x, pt.y };
    if (D.active) {
        D.allowed = *effect;
        bool c, s, a;
        keys_of(ks, &c, &s, &a);
        retarget(pointer_at(p), c, s, a);
        *effect = D.effect;
    } else {
        *effect = DROPEFFECT_NONE;
    }
    if (helper) IDropTargetHelper_DragOver(helper, &p, *effect);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE dt_leave(IDropTarget *self) {
    (void)self;
    if (helper) IDropTargetHelper_DragLeave(helper);
    if (D.ours) {               /* ours went back out: keep the list for when it returns */
        D.active = true;
        D.hot = 0;
        D.effect = DROPEFFECT_NONE;
    } else {
        drag_clear();
    }
    bare_wake();
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE dt_drop(IDropTarget *self, IDataObject *data, DWORD ks, POINTL pt, DWORD *effect) {
    (void)self;
    POINT p = { pt.x, pt.y };
    DWORD e = DROPEFFECT_NONE;
    if (D.active) {
        D.allowed = *effect;
        bool c, s, a;
        keys_of(ks, &c, &s, &a);
        retarget(pointer_at(p), c, s, a);
        e = D.effect;
    }
    if (helper) IDropTargetHelper_Drop(helper, data, &p, e);
    if (e != DROPEFFECT_NONE && !P.waiting) {
        P.waiting = true;
        P.paths = D.paths;      /* taken over */
        P.count = D.count;
        P.move = e == DROPEFFECT_MOVE;
        P.execute = D.hot_execute;
        P.arc_tab = D.from_arc ? D.arc_tab : NULL;
        wcsncpy(P.dir, D.hot_dir, ADDR_MAX - 1);
        P.dir[ADDR_MAX - 1] = 0;
        D.paths = NULL;
        D.count = 0;
    }
    if (e == DROPEFFECT_MOVE) {
        /* Conqueror moves the items itself: the source must not delete anything afterwards */
        set_dword(data, CFSTR_PERFORMEDDROPEFFECT, DROPEFFECT_NONE);
        set_dword(data, CFSTR_LOGICALPERFORMEDDROPEFFECT, DROPEFFECT_MOVE);
        e = DROPEFFECT_NONE;
    }
    *effect = e;
    bool ours = D.ours;
    drag_clear();
    D.ours = ours;              /* SHDoDragDrop is still returning */
    swallow = 2;
    bare_wake();
    return S_OK;
}

static IDropTargetVtbl dt_vtbl = { dt_query, dt_addref, dt_release, dt_enter, dt_over, dt_leave, dt_drop };
static IDropTarget drop_target = { &dt_vtbl };

static BOOL CALLBACK find_window(HWND w, LPARAM out) {
    if (!IsWindowVisible(w) || GetWindow(w, GW_OWNER)) return TRUE;
    *(HWND *)out = w;
    return FALSE;
}

static void register_target(void) {
    if (registered) return;
    HWND w = NULL;
    EnumThreadWindows(GetCurrentThreadId(), find_window, (LPARAM)&w);
    if (!w) return;
    main_hwnd = w;
    wchar_t cls[64] = L"";
    GetClassNameW(w, cls, 64);
    ui_dnd_log("window %p class %ls", (void *)w, cls);
    RevokeDragDrop(w);          /* SDL's own, which only passes file names on */
    if (SUCCEEDED(RegisterDragDrop(w, &drop_target))) registered = true;
    if (!helper)
        CoCreateInstance(&CLSID_DragDropHelper, NULL, CLSCTX_INPROC_SERVER, &IID_IDropTargetHelper, (void **)&helper);
}

/* ---- dragging out ------------------------------------------------------------------------------------------------- */

/* ---- archive entries: files made when the drop target asks ---------------------------------------------------- */

/* A data object that wraps the shell's own (SHCreateDataObject), which keeps what Windows sets on it during the drag
 * (the drag image, the drop description). CF_HDROP is answered here: the first request extracts the entries. The
 * object owns the ArcDrag, so a target that keeps the object after the drag still finds it. */
typedef struct ArcData {
    IDataObject iface;
    LONG refs;
    IDataObject *inner;
    ArcDrag *drag;
} ArcData;

#define AD(self) ((ArcData *)(self))

static HRESULT STDMETHODCALLTYPE ad_query(IDataObject *self, REFIID riid, void **out) {
    if (IsEqualIID(riid, &IID_IUnknown) || IsEqualIID(riid, &IID_IDataObject)) {
        *out = self;
        InterlockedIncrement(&AD(self)->refs);
        return S_OK;
    }
    *out = NULL;
    return E_NOINTERFACE;   /* not the inner object's async interface: the copy must ask through GetData */
}
static ULONG STDMETHODCALLTYPE ad_addref(IDataObject *self) { return (ULONG)InterlockedIncrement(&AD(self)->refs); }
static ULONG STDMETHODCALLTYPE ad_release(IDataObject *self) {
    LONG n = InterlockedDecrement(&AD(self)->refs);
    if (n == 0) {
        IDataObject_Release(AD(self)->inner);
        ui_arc_drag_end(AD(self)->drag);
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

static HRESULT STDMETHODCALLTYPE ad_get(IDataObject *self, FORMATETC *fe, STGMEDIUM *sm) {
    if (!is_hdrop(fe)) return IDataObject_GetData(AD(self)->inner, fe, sm);
    const wchar_t *const *paths;
    ui_dnd_log("archive files asked for");
    int n = ui_arc_drag_files(AD(self)->drag, &paths);
    if (!n) return E_FAIL;
    HGLOBAL mem = hdrop_of(paths, n);
    if (!mem) return E_OUTOFMEMORY;
    memset(sm, 0, sizeof *sm);
    sm->tymed = TYMED_HGLOBAL;
    sm->hGlobal = mem;
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE ad_get_here(IDataObject *self, FORMATETC *fe, STGMEDIUM *sm) {
    if (is_hdrop(fe)) return DATA_E_FORMATETC;
    return IDataObject_GetDataHere(AD(self)->inner, fe, sm);
}
static HRESULT STDMETHODCALLTYPE ad_query_get(IDataObject *self, FORMATETC *fe) {
    if (is_hdrop(fe)) return S_OK;
    return IDataObject_QueryGetData(AD(self)->inner, fe);
}
static HRESULT STDMETHODCALLTYPE ad_canonical(IDataObject *self, FORMATETC *in, FORMATETC *out) {
    return IDataObject_GetCanonicalFormatEtc(AD(self)->inner, in, out);
}
static HRESULT STDMETHODCALLTYPE ad_set(IDataObject *self, FORMATETC *fe, STGMEDIUM *sm, BOOL release) {
    if (is_hdrop(fe)) return E_NOTIMPL;
    return IDataObject_SetData(AD(self)->inner, fe, sm, release);
}
static HRESULT STDMETHODCALLTYPE ad_enum(IDataObject *self, DWORD dir, IEnumFORMATETC **out) {
    return IDataObject_EnumFormatEtc(AD(self)->inner, dir, out);   /* the inner object holds a CF_HDROP stand-in */
}
static HRESULT STDMETHODCALLTYPE ad_advise(IDataObject *self, FORMATETC *fe, DWORD f, IAdviseSink *s, DWORD *c) {
    (void)self; (void)fe; (void)f; (void)s; (void)c;
    return OLE_E_ADVISENOTSUPPORTED;
}
static HRESULT STDMETHODCALLTYPE ad_unadvise(IDataObject *self, DWORD c) { (void)self; (void)c; return OLE_E_ADVISENOTSUPPORTED; }
static HRESULT STDMETHODCALLTYPE ad_enum_advise(IDataObject *self, IEnumSTATDATA **out) {
    (void)self;
    *out = NULL;
    return OLE_E_ADVISENOTSUPPORTED;
}

static IDataObjectVtbl ad_vtbl = { ad_query, ad_addref, ad_release, ad_get, ad_get_here, ad_query_get, ad_canonical,
                                   ad_set, ad_enum, ad_advise, ad_unadvise, ad_enum_advise };

/* Takes the drag: the object frees it. */
static IDataObject *arc_data(ArcDrag *drag) {
    ArcData *o = calloc(1, sizeof *o);
    if (!o || FAILED(SHCreateDataObject(NULL, 0, NULL, NULL, &IID_IDataObject, (void **)&o->inner))) {
        free(o);
        ui_arc_drag_end(drag);
        return NULL;
    }
    o->iface.lpVtbl = &ad_vtbl;
    o->refs = 1;
    o->drag = drag;
    const wchar_t *none = L"";
    HGLOBAL stand_in = hdrop_of(&none, 0);   /* so the format list names files; never handed out */
    FORMATETC fe = { CF_HDROP, NULL, DVASPECT_CONTENT, -1, TYMED_HGLOBAL };
    STGMEDIUM sm = { .tymed = TYMED_HGLOBAL, .hGlobal = stand_in };
    if (stand_in && FAILED(IDataObject_SetData(o->inner, &fe, &sm, TRUE))) GlobalFree(stand_in);
    set_dword(&o->iface, CFSTR_PREFERREDDROPEFFECT, DROPEFFECT_COPY);
    return &o->iface;
}

/* The shell's data object for the items, as Explorer makes for its own: files, shell IDs and the drag image. */
static void drag_out(void) {
    IDataObject *obj = NULL;
    if (D.arc) {
        obj = arc_data(D.arc);
        D.arc = NULL;           /* the object owns it now */
    } else {
        obj = clip_shell_data((const wchar_t *const *)D.paths, D.count);
    }
    if (!obj) { drag_clear(); app_toast("Couldn't start dragging these items."); return; }
    D.internal = false;
    D.ours = true;
    D.active = true;
    D.hot = 0;
    D.effect = DROPEFFECT_NONE;
    DWORD done = DROPEFFECT_NONE;
    SHDoDragDrop(main_hwnd, obj, NULL, D.allowed ? D.allowed : DROPEFFECT_COPY | DROPEFFECT_MOVE | DROPEFFECT_LINK,
                 &done);
    IDataObject_Release(obj);
    ui_dnd_log("windows drag done, effect %lu", done);
    drag_clear();
    swallow = 2;
    /* Windows's loop took the button's release: tell the window so it doesn't think the button is still down */
    POINT p;
    GetCursorPos(&p);
    ScreenToClient(main_hwnd, &p);
    PostMessageW(main_hwnd, WM_LBUTTONUP, 0, MAKELPARAM(p.x, p.y));
    for (int i = 0; i < app.tab_count; i++)
        if (app.tabs[i]->kind == LOC_DIR) tab_reload(app.tabs[i], false);
    bare_wake();
}

/* ---- our own drag, inside the window --------------------------------------------------------------------------- */

static struct {
    BareId id;
    BareVec2 at;
    bool armed;
} Press;

bool ui_dnd_press(BareId id, bool pressed, BareRect r) {
    if (!pressed) {
        if (Press.armed && Press.id == id) Press.armed = false;
        return false;
    }
    if (D.active) return false;
    BareVec2 m = bare_mouse();
    if (!Press.armed || Press.id != id) {
        /* only the item actually under the pointer: never drag one Bare still had there a frame ago */
        if (m.x < r.x || m.y < r.y || m.x >= r.x + r.w || m.y >= r.y + r.h) return false;
        ui_dnd_log("arm %08x at %.0f,%.0f", (unsigned)id, m.x, m.y);
        Press.armed = true;
        Press.id = id;
        Press.at = m;
        return false;
    }
    float dx = m.x - Press.at.x, dy = m.y - Press.at.y;
    if (dx * dx + dy * dy < 36.0f) return false;
    Press.armed = false;
    return true;
}

void ui_dnd_start(Tab *t) {
    if (D.active || !t) return;
    wchar_t **list;
    int n = ui_xfer_selection(t, &list);
    if (!n) return;
    drag_clear();
    if (t->arc && !(D.arc = ui_arc_drag_begin(t))) { free_paths(list, n); return; }
    D.from_arc = D.arc != NULL;
    D.arc_tab = t->arc ? t : NULL;
    D.paths = list;
    D.count = n;
    D.allowed = D.from_arc ? DROPEFFECT_COPY : DROPEFFECT_COPY | DROPEFFECT_MOVE | DROPEFFECT_LINK;
    D.active = true;
    D.internal = true;
    app.menu = MENU_NONE;
    ui_dnd_log("start %d items, first %ls", n, list[0]);
}

static bool button_down(void) {
    int vk = GetSystemMetrics(SM_SWAPBUTTON) ? VK_RBUTTON : VK_LBUTTON;
    return (GetAsyncKeyState(vk) & 0x8000) != 0;
}

void ui_dnd_frame(void) {
    zones_publish();
    if (!registered) register_target();
    if (swallow > 0) swallow--;
    if (P.waiting) {
        P.waiting = false;
        if (P.arc_tab) ui_arc_extract_selected_to(P.arc_tab, P.dir);
        else if (P.execute) open_with_drop(P.dir, P.paths, P.count);
        else ui_xfer_drop((const wchar_t *const *)P.paths, P.count, P.move, P.dir);
        free_paths(P.paths, P.count);
        P.paths = NULL;
        P.count = 0;
        P.arc_tab = NULL;
    }
    if (!D.internal) return;
    POINT sp;
    GetCursorPos(&sp);
    BareVec2 at = pointer_at(sp);
    bool ctrl = bare_key_down(BARE_KEY_CTRL), shift = bare_key_down(BARE_KEY_SHIFT), alt = bare_key_down(BARE_KEY_ALT);
    if (bare_key_pressed(BARE_KEY_ESCAPE)) { ui_dnd_log("escape"); drag_clear(); swallow = 2; return; }
    if (!button_down()) {
        retarget(at, ctrl, shift, alt);
        ui_dnd_log("release at %.0f,%.0f effect %lu into %ls", at.x, at.y, D.effect, D.hot_dir);
        DWORD e = D.effect;
        if (e != DROPEFFECT_NONE && D.from_arc) {
            ui_arc_extract_selected_to(D.arc_tab, D.hot_dir);
        } else if (e != DROPEFFECT_NONE) {
            if (D.hot_execute) open_with_drop(D.hot_dir, D.paths, D.count);
            else ui_xfer_drop((const wchar_t *const *)D.paths, D.count, e == DROPEFFECT_MOVE, D.hot_dir);
        }
        drag_clear();
        swallow = 2;
        return;
    }
    if (at.x < 0 || at.y < 0 || at.x >= app.win.x || at.y >= app.win.y) {
        ui_dnd_log("out at %.0f,%.0f (window %.0fx%.0f)", at.x, at.y, app.win.x, app.win.y);
        D.to_ole = true;        /* out of the window: Windows carries it on */
        D.hot = 0;
        return;
    }
    retarget(at, ctrl, shift, alt);
    bare_wake_in(0.05f);        /* keeps up with the modifier keys and the pointer */
}

void ui_dnd_after_frame(void) {
    if (!D.to_ole) return;
    D.to_ole = false;
    zones_publish();
    drag_out();
}

/* ---- what's being dragged, at the pointer ------------------------------------------------------------------------ */

void ui_dnd_overlay(void) {
    if (!D.internal || D.to_ole) return;
    char what[NAME_MAX_U8 + 40], where[NAME_MAX_U8], label[NAME_MAX_U8 * 2 + 40];
    if (D.count == 1) {
        char name[NAME_MAX_U8];
        u8_from_w(name, sizeof name, path_leaf(D.paths[0]), -1);
        snprintf(what, sizeof what, "%s", name);
    } else {
        snprintf(what, sizeof what, "%d items", D.count);
    }
    uint32_t glyph = IC_COPY;
    BareColor tint = L.accent;
    if (D.effect != DROPEFFECT_NONE) {
        dir_name(D.hot_dir, where, sizeof where);
        if (D.hot_execute) snprintf(label, sizeof label, "Open with %s", where);
        else snprintf(label, sizeof label, "%s to %s", D.effect == DROPEFFECT_MOVE ? "Move" : "Copy", where);
        glyph = D.hot_execute ? IC_DOC : D.effect == DROPEFFECT_MOVE ? IC_CUT : IC_COPY;
    } else if (D.refusal == REFUSE_ITSELF) {
        snprintf(label, sizeof label, "Can't go inside itself");
        glyph = IC_WARN;
        tint = L.muted;
    } else if (D.refusal == REFUSE_HERE) {
        snprintf(label, sizeof label, D.count == 1 ? "It's already here" : "They're already here");
        glyph = IC_INFO;
        tint = L.muted;
    } else if (D.refusal == REFUSE_ARCHIVE) {
        snprintf(label, sizeof label, "Extract the entries first");
        glyph = IC_INFO;
        tint = L.muted;
    } else if (D.refusal == REFUSE_LINK) {
        snprintf(label, sizeof label, "Shortcuts can't be made here");
        glyph = IC_INFO;
        tint = L.muted;
    } else {
        label[0] = 0;
    }
    float x = D.at.x + 14, y = D.at.y + 18;
    if (x > app.win.x - 260) x = app.win.x - 260;
    if (y > app.win.y - 60) y = app.win.y - 60;
    bare_column(.id = BARE_ID("dnd_ghost"), .position = BARE_ABSOLUTE, .x = x, .y = y, .padding = 10, .gap = 4,
                .max_width = 320, .radius = L.liquid ? 14.0f : 6.0f, .passthrough = true,
                .glass = L.liquid ? L.glass_menu : (BareGlass){ 0 }, .color = L.liquid ? BARE_CLEAR : L.bar,
                .border = 1, .border_color = L.hairline, .shadow = L.float_shadow) {
        bare_row(.gap = 8, .align = BARE_CENTER) {
            ui_icon(D.count == 1 ? IC_DOC : IC_FOLDER, 14, L.muted);
            bare_text(what, .font = app.font, .size = L.font, .color = L.text, .nowrap = true, .ellipsis = true,
                      .shadow = L.text_shadow);
        }
        if (label[0]) {
            bare_row(.gap = 8, .align = BARE_CENTER) {
                ui_icon(glyph, 13, tint);
                bare_text(label, .font = app.font, .size = L.font - 1, .color = D.effect ? L.text : L.muted,
                          .weight = D.effect ? BARE_SEMIBOLD : BARE_REGULAR, .nowrap = true, .ellipsis = true,
                          .shadow = L.text_shadow);
            }
        }
    }
}
