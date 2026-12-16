/* shell.c: what Windows knows about files, for display.
 *
 * Icons come from the system image list (the same pictures Explorer shows),
 * looked up by extension with SHGFI_USEFILEATTRIBUTES so the file itself is
 * never touched, and cached per extension as Bare images. Drives are read on
 * a background thread: a disconnected share or an empty card reader can block
 * for seconds, and the UI must not. */
#define COBJMACROS
#include "app.h"
#include "db.h"

#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>
#include <commctrl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef SHIL_EXTRALARGE
#define SHIL_EXTRALARGE 2
#endif
#ifndef SHIL_JUMBO
#define SHIL_JUMBO 4
#endif

static const GUID iid_image_list = { 0x46EB5926, 0x582E, 0x4017, { 0x9F, 0xDF, 0xE8, 0x99, 0x8D, 0xAA, 0x09, 0x50 } };
static HIMAGELIST list48, list256;

static bool pick_path(const wchar_t *initial, wchar_t *path, int cap, bool folders_only,
                      const wchar_t *title, const COMDLG_FILTERSPEC *types, UINT type_count) {
    IFileOpenDialog *dialog = NULL;
    if (FAILED(CoCreateInstance(&CLSID_FileOpenDialog, NULL, CLSCTX_INPROC_SERVER, &IID_IFileOpenDialog,
                                (void **)&dialog))) return false;
    FILEOPENDIALOGOPTIONS options;
    HRESULT hr = IFileOpenDialog_GetOptions(dialog, &options);
    if (SUCCEEDED(hr)) hr = IFileOpenDialog_SetOptions(dialog, options | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST |
                                                       (folders_only ? FOS_PICKFOLDERS : FOS_FILEMUSTEXIST));
    if (SUCCEEDED(hr) && !folders_only) {
        if (types && type_count) IFileOpenDialog_SetFileTypes(dialog, type_count, types);
        if (title) IFileOpenDialog_SetTitle(dialog, title);
    }
    if (SUCCEEDED(hr) && initial && initial[0]) {
        IShellItem *folder = NULL;
        if (SUCCEEDED(SHCreateItemFromParsingName(initial, NULL, &IID_IShellItem, (void **)&folder))) {
            IFileOpenDialog_SetFolder(dialog, folder);
            IShellItem_Release(folder);
        }
    }
    if (SUCCEEDED(hr)) hr = IFileOpenDialog_Show(dialog, GetActiveWindow());
    IShellItem *picked = NULL;
    if (SUCCEEDED(hr)) hr = IFileOpenDialog_GetResult(dialog, &picked);
    PWSTR name = NULL;
    if (SUCCEEDED(hr)) hr = IShellItem_GetDisplayName(picked, SIGDN_FILESYSPATH, &name);
    bool ok = SUCCEEDED(hr) && name && (int)wcslen(name) < cap;
    if (ok) wcscpy(path, name);
    CoTaskMemFree(name);
    if (picked) IShellItem_Release(picked);
    IFileOpenDialog_Release(dialog);
    return ok;
}

bool shell_pick_folder(const wchar_t *initial, wchar_t *path, int cap) {
    return pick_path(initial, path, cap, true, NULL, NULL, 0);
}

/* Several files (and only files): their full paths in *out, a malloc'd array of malloc'd strings. */
int shell_pick_files(const wchar_t *initial, const wchar_t *title, wchar_t ***out) {
    *out = NULL;
    IFileOpenDialog *dialog = NULL;
    if (FAILED(CoCreateInstance(&CLSID_FileOpenDialog, NULL, CLSCTX_INPROC_SERVER, &IID_IFileOpenDialog,
                                (void **)&dialog))) return 0;
    FILEOPENDIALOGOPTIONS options;
    HRESULT hr = IFileOpenDialog_GetOptions(dialog, &options);
    if (SUCCEEDED(hr)) hr = IFileOpenDialog_SetOptions(dialog, options | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST |
                                                       FOS_FILEMUSTEXIST | FOS_ALLOWMULTISELECT);
    if (SUCCEEDED(hr) && title) IFileOpenDialog_SetTitle(dialog, title);
    if (SUCCEEDED(hr) && initial && initial[0]) {
        IShellItem *folder = NULL;
        if (SUCCEEDED(SHCreateItemFromParsingName(initial, NULL, &IID_IShellItem, (void **)&folder))) {
            IFileOpenDialog_SetFolder(dialog, folder);
            IShellItem_Release(folder);
        }
    }
    if (SUCCEEDED(hr)) hr = IFileOpenDialog_Show(dialog, GetActiveWindow());
    IShellItemArray *items = NULL;
    if (SUCCEEDED(hr)) hr = IFileOpenDialog_GetResults(dialog, &items);
    DWORD n = 0;
    if (SUCCEEDED(hr)) hr = IShellItemArray_GetCount(items, &n);
    int got = 0;
    wchar_t **list = SUCCEEDED(hr) && n ? calloc(n, sizeof *list) : NULL;
    for (DWORD i = 0; list && i < n; i++) {
        IShellItem *it = NULL;
        PWSTR name = NULL;
        if (SUCCEEDED(IShellItemArray_GetItemAt(items, i, &it)) &&
            SUCCEEDED(IShellItem_GetDisplayName(it, SIGDN_FILESYSPATH, &name)) && name)
            if ((list[got] = w_dup(name)) != NULL) got++;
        CoTaskMemFree(name);
        if (it) IShellItem_Release(it);
    }
    if (items) IShellItemArray_Release(items);
    IFileOpenDialog_Release(dialog);
    if (!got) { free(list); return 0; }
    *out = list;
    return got;
}

static bool code_executable(const wchar_t *path) {
    DWORD type;
    return _wcsicmp(path_leaf(path), L"Code.exe") == 0 && GetBinaryTypeW(path, &type);
}

static bool code_path(wchar_t *out, int cap) {
    char setting[ADDR_MAX * 3];
    if (db_get_text("integrations.code", setting, sizeof setting)) {
        w_from_u8(out, cap, setting, -1);
        return code_executable(out);
    }
    static const struct { const GUID *base; const wchar_t *leaf; } installs[] = {
        { &FOLDERID_LocalAppData, L"Programs\\Microsoft VS Code\\Code.exe" },
        { &FOLDERID_ProgramFiles, L"Microsoft VS Code\\Code.exe" },
    };
    for (int i = 0; i < countof(installs); i++) {
        PWSTR base = NULL;
        if (FAILED(SHGetKnownFolderPath(installs[i].base, KF_FLAG_DONT_VERIFY, NULL, &base))) continue;
        bool found = path_join(out, cap, base, installs[i].leaf) && code_executable(out);
        CoTaskMemFree(base);
        if (found) return true;
    }
    return fs_find_tool(L"CONQUEROR_CODE", L"Code.exe", out, cap) && code_executable(out);
}

void ui_locate_code(void) {
    static const COMDLG_FILTERSPEC types[] = { { L"VS Code executable", L"Code.exe" } };
    wchar_t exe[ADDR_MAX];
    if (!pick_path(NULL, exe, ADDR_MAX, false, L"Locate Code.exe", types, 1)) return;
    if (!code_executable(exe)) { app_toast("Select the Code.exe from your VS Code installation."); return; }
    char path[ADDR_MAX * 3];
    u8_from_w(path, sizeof path, exe, -1);
    db_set_text("integrations.code", path);
    app_toast("Saved the VS Code location.");
}

void ui_locate_mpv(void) {
    static const COMDLG_FILTERSPEC types[] = { { L"mpv executable", L"mpv.exe;mpv.com;ConquerorPlayer.exe" } };
    wchar_t exe[ADDR_MAX];
    if (!pick_path(NULL, exe, ADDR_MAX, false, L"Locate mpv.exe", types, 1)) return;
    if (!player_set_mpv(exe)) { app_toast("Select an executable file, such as mpv.exe."); return; }
    app_toast("Saved the mpv location.");
}

void ui_open_code(const wchar_t *const *paths, int n) {
    if (!paths || n <= 0) { app_toast("Select files or open a folder first."); return; }
    wchar_t exe[ADDR_MAX], workdir[ADDR_MAX];
    if (!code_path(exe, ADDR_MAX) || !path_parent(exe, workdir, ADDR_MAX)) {
        app_toast("VS Code is unavailable. Use Locate Code in Ctrl+K to choose its executable.");
        return;
    }
    wchar_t cmd[32767];
    int at = 0;
    bool ok = win_arg_append(cmd, countof(cmd), &at, exe) && win_arg_append(cmd, countof(cmd), &at, L"--new-window");
    for (int i = 0; i < n && ok; i++) {
        wchar_t api[ADDR_MAX + 16];
        if (!paths[i] || !paths[i][0]) return;
        path_for_api(api, countof(api), paths[i]);
        if (GetFileAttributesW(api) == INVALID_FILE_ATTRIBUTES) {
            app_toast("A selected path is unavailable. Refresh and try again.");
            return;
        }
        ok = win_arg_append(cmd, countof(cmd), &at, paths[i]);
    }
    if (!ok) { app_toast("Select fewer paths to open in VS Code at once."); return; }
    STARTUPINFOW si = { sizeof si };
    PROCESS_INFORMATION pi = { 0 };
    if (!CreateProcessW(exe, cmd, NULL, NULL, FALSE, 0, NULL, workdir, &si, &pi)) {
        app_toast("Couldn't open VS Code (Windows error %lu).", GetLastError());
        return;
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
}

/* ---- icons ------------------------------------------------------------------------------ */

/* Draws an icon, draw x draw pixels at (at, at), into a size x size 32-bit DIB and turns it into
 * straight-alpha RGBA. *extent: how far right or down the icon's pixels reach (to spot small icons
 * that Windows left in the corner of a jumbo one). */
static unsigned char *icon_pixels(HICON icon, int size, int at, int draw, int *extent) {
    if (extent) *extent = 0;
    if (!icon) return NULL;
    BITMAPINFO bi = { 0 };
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = size;
    bi.bmiHeader.biHeight = -size;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    void *bits = NULL;
    HDC dc = CreateCompatibleDC(NULL);
    HBITMAP bmp = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, NULL, 0);
    if (!bmp || !bits) { DeleteDC(dc); return NULL; }
    HGDIOBJ old = SelectObject(dc, bmp);
    memset(bits, 0, (size_t)size * size * 4);
    DrawIconEx(dc, at, at, icon, draw, draw, 0, NULL, DI_NORMAL);
    GdiFlush();
    unsigned char *p = bits;
    int n = size * size;
    bool alpha = false;
    for (int i = 0; i < n && !alpha; i++) alpha = p[i * 4 + 3] != 0;
    unsigned char *rgba = malloc((size_t)n * 4);
    if (rgba) {
        int bottom = -1, right = -1;   /* trim nothing, but find whether the icon is all blank */
        for (int i = 0; i < n; i++) {
            unsigned b = p[i * 4], g = p[i * 4 + 1], r = p[i * 4 + 2], a = p[i * 4 + 3];
            if (!alpha) a = (r | g | b) ? 255 : 0;   /* old icons without alpha */
            if (a > 0 && a < 255) {   /* premultiplied -> straight */
                r = r * 255 / a; g = g * 255 / a; b = b * 255 / a;
                if (r > 255) r = 255;
                if (g > 255) g = 255;
                if (b > 255) b = 255;
            }
            rgba[i * 4] = (unsigned char)r;
            rgba[i * 4 + 1] = (unsigned char)g;
            rgba[i * 4 + 2] = (unsigned char)b;
            rgba[i * 4 + 3] = (unsigned char)a;
            if (a) {
                int y = i / size, x = i % size;
                if (y > bottom) bottom = y;
                if (x > right) right = x;
            }
        }
        if (extent) *extent = (bottom > right ? bottom : right) + 1;
        if (bottom < 0) { free(rgba); rgba = NULL; }   /* all blank */
    }
    SelectObject(dc, old);
    DeleteObject(bmp);
    DeleteDC(dc);
    return rgba;
}

/* A system image list icon as RGBA, 48 or 256 px square (any thread). */
static unsigned char *pixels_from_index(int index, bool big) {
    HIMAGELIST l = big ? list256 : list48;
    if (!l || index < 0) return NULL;
    HICON icon = ImageList_GetIcon(l, index, ILD_TRANSPARENT);
    int extent = 0;
    unsigned char *px = icon_pixels(icon, big ? 256 : 48, 0, big ? 256 : 48, &extent);
    if (icon) DestroyIcon(icon);
    if (big && px && extent <= 64 && list48) {
        /* A type with no large art: Windows puts its small icon in the jumbo slot's corner. Centre
         * the 48 px one instead, at half the tile, the way Explorer frames it. */
        free(px);
        icon = ImageList_GetIcon(list48, index, ILD_TRANSPARENT);
        px = icon_pixels(icon, 256, 64, 128, NULL);
        if (icon) DestroyIcon(icon);
    }
    return px;
}

static BareImage image_from_pixels(unsigned char *px, int size) {
    BareImage img = px ? bare_image_from_pixels(size, size, px) : 0;
    free(px);
    return img;
}

static BareImage image_from_index(int index, bool big) {
    return image_from_pixels(pixels_from_index(index, big), big ? 256 : 48);
}

/* ---- types by extension ------------------------------------------------------------------ */

/* Types resolve on a worker: the shell's lookups can take a while the first time a handler loads
 * (hundreds of ms for some), and a frame must never wait for them. Until a type is ready its rows
 * show a generic glyph and "EXT File"; the worker wakes the UI when the real ones are in. */
enum { TYPE_QUEUED, TYPE_RESOLVED, TYPE_READY };

typedef struct TypeSlot {
    char ext[32];
    bool used;
    volatile LONG state;            /* TYPE_*: the worker moves QUEUED -> RESOLVED, the UI RESOLVED -> READY */
    volatile LONG want_big;         /* 1: asked for, 2: pixels in big_px */
    int index;
    char name[80];                  /* from the worker */
    unsigned char *px, *big_px;     /* from the worker, made into images by the UI */
    ShellType type;
} TypeSlot;

static TypeSlot types[1024];
static TypeSlot folder_slot;

static CRITICAL_SECTION type_lock;
static TypeSlot *type_queue[2048];
static int type_head, type_tail;
static HANDLE type_event, type_thread;
static volatile LONG type_stop;

static void type_enqueue(TypeSlot *s) {
    EnterCriticalSection(&type_lock);
    if (type_tail - type_head < countof(type_queue)) type_queue[type_tail++ % countof(type_queue)] = s;
    LeaveCriticalSection(&type_lock);
    SetEvent(type_event);
}

static void resolve_type(TypeSlot *s) {
    wchar_t probe[48];
    DWORD attrs = FILE_ATTRIBUTE_NORMAL;
    if (s == &folder_slot) {
        wcscpy(probe, L"folder");
        attrs = FILE_ATTRIBUTE_DIRECTORY;
    } else if (s->ext[0]) {
        _snwprintf(probe, countof(probe), L"file.%hs", s->ext);
        probe[countof(probe) - 1] = 0;
    } else {
        wcscpy(probe, L"file");
    }
    SHFILEINFOW fi;
    memset(&fi, 0, sizeof fi);
    s->index = -1;
    if (SHGetFileInfoW(probe, attrs, &fi, sizeof fi, SHGFI_USEFILEATTRIBUTES | SHGFI_SYSICONINDEX | SHGFI_TYPENAME))
        s->index = fi.iIcon;
    u8_from_w(s->name, sizeof s->name, fi.szTypeName, -1);
    s->px = pixels_from_index(s->index, false);
}

static DWORD WINAPI type_worker(void *arg) {
    (void)arg;
    CoInitializeEx(NULL, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    while (!InterlockedCompareExchange(&type_stop, 0, 0)) {
        TypeSlot *s = NULL;
        EnterCriticalSection(&type_lock);
        if (type_head < type_tail) s = type_queue[type_head++ % countof(type_queue)];
        LeaveCriticalSection(&type_lock);
        if (!s) { WaitForSingleObject(type_event, INFINITE); continue; }
        if (InterlockedCompareExchange(&s->state, 0, 0) == TYPE_QUEUED) {
            resolve_type(s);
            InterlockedExchange(&s->state, TYPE_RESOLVED);
        }
        if (InterlockedCompareExchange(&s->want_big, 0, 0) == 1) {
            s->big_px = pixels_from_index(s->index, true);
            InterlockedExchange(&s->want_big, 2);
        }
        app_wake();
    }
    CoUninitialize();
    return 0;
}

/* The UI's side: takes in what the worker finished. */
static TypeSlot *settle(TypeSlot *s) {
    if (InterlockedCompareExchange(&s->state, 0, 0) == TYPE_RESOLVED) {
        if (s->name[0]) memcpy(s->type.name, s->name, sizeof s->type.name);
        s->type.icon = image_from_pixels(s->px, 48);
        s->px = NULL;
        InterlockedExchange(&s->state, TYPE_READY);
    }
    if (InterlockedCompareExchange(&s->want_big, 0, 0) == 2 && !s->type.big) {
        s->type.big = image_from_pixels(s->big_px, 256);
        s->big_px = NULL;
    }
    return s;
}

ShellType *shell_folder_type(void) {
    if (!folder_slot.used) {   /* the one every folder needs: resolved here, once */
        folder_slot.used = true;
        snprintf(folder_slot.type.name, sizeof folder_slot.type.name, "File folder");
        resolve_type(&folder_slot);
        InterlockedExchange(&folder_slot.state, TYPE_RESOLVED);
    }
    return &settle(&folder_slot)->type;
}

static TypeSlot *slot_for(const FsEntry *e) {
    if (fs_is_dir(e)) { shell_folder_type(); return &folder_slot; }
    char ext[32];
    int n = e->name_len - e->ext;
    if (n <= 0 || n >= (int)sizeof ext) n = 0;
    for (int i = 0; i < n; i++) {
        char c = e->name[e->ext + i];
        ext[i] = (c >= 'A' && c <= 'Z') ? (char)(c + 32) : c;
    }
    ext[n] = 0;
    uint32_t h = 2166136261u;
    for (int i = 0; i < n; i++) h = (h ^ (unsigned char)ext[i]) * 16777619u;
    for (int k = 0; k < countof(types); k++) {
        TypeSlot *s = &types[(h + (uint32_t)k) & (countof(types) - 1)];
        if (s->used && strcmp(s->ext, ext) == 0) return settle(s);
        if (!s->used) {
            s->used = true;
            strcpy(s->ext, ext);
            /* until the shell answers: "PDF File", like Explorer for a type it doesn't know */
            char up[32];
            for (int i = 0; i <= n; i++) up[i] = (ext[i] >= 'a' && ext[i] <= 'z') ? (char)(ext[i] - 32) : ext[i];
            snprintf(s->type.name, sizeof s->type.name, n ? "%s File" : "File", up);
            type_enqueue(s);
            return s;
        }
    }
    return &types[0];
}

ShellType *shell_type(const FsEntry *e) { return &slot_for(e)->type; }

BareImage shell_big_icon(const FsEntry *e) {
    TypeSlot *s = slot_for(e);
    if (!s->type.big && InterlockedCompareExchange(&s->want_big, 1, 0) == 0) {
        if (s == &folder_slot) {   /* resolved on this thread already */
            s->type.big = image_from_index(s->index, true);
            InterlockedExchange(&s->want_big, 2);
        } else {
            type_enqueue(s);
        }
    }
    return s->type.big;
}

/* pending: the small icon's pixels from shell_path_icon_prefetch, made into a picture on first use */
typedef struct PathIcon { wchar_t path[MAX_PATH]; BareImage normal, big; int index; unsigned char *pending; } PathIcon;
static PathIcon path_icons[160];
static int path_icon_count;

static int path_index(const wchar_t *path) {
    SHFILEINFOW fi;
    memset(&fi, 0, sizeof fi);
    return SHGetFileInfoW(path, 0, &fi, sizeof fi, SHGFI_SYSICONINDEX) ? fi.iIcon : -1;
}

static PathIcon *path_icon_find(const wchar_t *path) {
    for (int i = 0; i < path_icon_count; i++)
        if (_wcsicmp(path_icons[i].path, path) == 0) return &path_icons[i];
    return NULL;
}

/* SHGetFileInfoW takes about 5 ms for each special folder the first time. Pinned folders are looked up here,
 * while the GPU device is made, so the first frame only turns their pixels into pictures. No Bare calls: there
 * is no window yet. */
void shell_path_icon_prefetch(const wchar_t *path) {
    if (path_icon_find(path) || path_icon_count >= countof(path_icons)) return;
    PathIcon *p = &path_icons[path_icon_count++];
    wcsncpy(p->path, path, MAX_PATH - 1);
    p->index = path_index(path);
    p->pending = pixels_from_index(p->index, false);
}

BareImage shell_path_icon(const wchar_t *path, bool big) {
    PathIcon *p = path_icon_find(path);
    if (!p) {
        if (path_icon_count >= countof(path_icons)) return 0;
        p = &path_icons[path_icon_count++];
        wcsncpy(p->path, path, MAX_PATH - 1);
        p->index = path_index(path);
        p->normal = image_from_index(p->index, false);
    } else if (p->pending) {
        p->normal = image_from_pixels(p->pending, 48);   /* frees the pixels */
        p->pending = NULL;
    }
    if (big && !p->big) p->big = image_from_index(p->index, true);
    return big ? p->big : p->normal;
}

/* ---- places ------------------------------------------------------------------------------- */

int shell_places(Place *out, int max) {
    static const struct { const GUID *id; uint32_t glyph; const char *key; } known[] = {
        { &FOLDERID_Desktop, IC_DESKTOP, "desktop" },     { &FOLDERID_Downloads, IC_DOWNLOAD, "downloads" },
        { &FOLDERID_Documents, IC_DOCUMENTS, "documents" }, { &FOLDERID_Pictures, IC_PICTURES, "pictures" },
        { &FOLDERID_Music, IC_MUSIC, "music" },           { &FOLDERID_Videos, IC_VIDEO, "videos" },
    };
    int n = 0;
    for (int i = 0; i < countof(known) && n < max; i++) {
        PWSTR path = NULL, def = NULL;
        if (SUCCEEDED(SHGetKnownFolderPath(known[i].id, 0, NULL, &path)) && path) {
            Place *p = &out[n];
            memset(p, 0, sizeof *p);
            wcsncpy(p->path, path, MAX_PATH - 1);
            p->path[MAX_PATH - 1] = 0;
            if (SUCCEEDED(SHGetKnownFolderPath(known[i].id, KF_FLAG_DEFAULT_PATH | KF_FLAG_DONT_VERIFY, NULL, &def)) && def)
                wcsncpy(p->def, def, MAX_PATH - 1);
            CoTaskMemFree(def);
            p->key = known[i].key;
            SHFILEINFOW fi;
            memset(&fi, 0, sizeof fi);
            if (SHGetFileInfoW(path, 0, &fi, sizeof fi, SHGFI_DISPLAYNAME) && fi.szDisplayName[0])
                u8_from_w(p->name, sizeof p->name, fi.szDisplayName, -1);
            else
                u8_from_w(p->name, sizeof p->name, path_leaf(path), -1);
            p->glyph = known[i].glyph;
            n++;
        }
        CoTaskMemFree(path);
    }
    return n;
}

/* ---- drives (background) -------------------------------------------------------------------- */

static SRWLOCK drive_lock = SRWLOCK_INIT;
static Drive drives[26];
static int drive_icon_index[26];
static BareImage drive_icons[26][2];
static int drive_count;
static HANDLE drive_event, drive_thread;
static volatile LONG drive_stop;

static DWORD WINAPI drive_worker(void *arg) {
    (void)arg;
    CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    while (!drive_stop) {
        Drive found[26];
        int idx[26];
        int n = 0;
        DWORD mask = GetLogicalDrives();
        UINT old_mode = SetErrorMode(SEM_FAILCRITICALERRORS);
        for (int i = 0; i < 26 && !drive_stop; i++) {
            if (!(mask & (1u << i))) continue;
            Drive *d = &found[n];
            memset(d, 0, sizeof *d);
            _snwprintf(d->root, countof(d->root), L"%c:\\", 'A' + i);
            d->type = GetDriveTypeW(d->root);
            ULARGE_INTEGER avail, total, freeb;
            d->ready = GetDiskFreeSpaceExW(d->root, &avail, &total, &freeb) != 0;
            if (d->ready) { d->total = total.QuadPart; d->free = freeb.QuadPart; }
            SHFILEINFOW fi;
            memset(&fi, 0, sizeof fi);
            idx[n] = -1;
            if (SHGetFileInfoW(d->root, 0, &fi, sizeof fi, SHGFI_DISPLAYNAME | SHGFI_SYSICONINDEX)) {
                u8_from_w(d->label, sizeof d->label, fi.szDisplayName, -1);
                idx[n] = fi.iIcon;
            }
            if (!d->label[0]) snprintf(d->label, sizeof d->label, "Drive (%c:)", 'A' + i);
            n++;
        }
        SetErrorMode(old_mode);
        AcquireSRWLockExclusive(&drive_lock);
        memcpy(drives, found, sizeof(Drive) * (size_t)n);
        for (int i = 0; i < n; i++) {
            if (drive_icon_index[i] != idx[i]) {   /* the main thread remakes these images */
                drive_icon_index[i] = idx[i];
                drive_icons[i][0] = drive_icons[i][1] = (BareImage)-1;
            }
        }
        drive_count = n;
        ReleaseSRWLockExclusive(&drive_lock);
        app_wake();
        WaitForSingleObject(drive_event, 15000);
    }
    CoUninitialize();
    return 0;
}

int shell_drives(Drive *out, int max) {
    AcquireSRWLockShared(&drive_lock);
    int n = drive_count < max ? drive_count : max;
    memcpy(out, drives, sizeof(Drive) * (size_t)n);
    ReleaseSRWLockShared(&drive_lock);
    return n;
}

void shell_refresh_drives(void) { if (drive_event) SetEvent(drive_event); }

BareImage shell_drive_icon(const wchar_t *root, bool big) {
    BareImage img = 0;
    int idx = -1, slot = -1;
    AcquireSRWLockShared(&drive_lock);
    for (int i = 0; i < drive_count; i++)
        if (_wcsicmp(drives[i].root, root) == 0) {
            slot = i;
            idx = drive_icon_index[i];
            img = drive_icons[i][big ? 1 : 0];
        }
    ReleaseSRWLockShared(&drive_lock);
    if (slot < 0) return 0;
    if (img == (BareImage)-1 || (big && !img)) {
        BareImage made = image_from_index(idx, big);
        AcquireSRWLockExclusive(&drive_lock);
        if (drive_icon_index[slot] == idx) drive_icons[slot][big ? 1 : 0] = made;
        ReleaseSRWLockExclusive(&drive_lock);
        img = made;
    }
    return img == (BareImage)-1 ? 0 : img;
}

/* ---- system settings ------------------------------------------------------------------------ */

bool shell_dark_mode(void) {
    DWORD v = 1, size = sizeof v;
    if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                     L"AppsUseLightTheme", RRF_RT_REG_DWORD, NULL, &v, &size) != ERROR_SUCCESS)
        return true;
    return v == 0;
}

BareColor shell_accent(void) {
    DWORD v = 0, size = sizeof v;
    if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\DWM", L"AccentColor", RRF_RT_REG_DWORD, NULL,
                     &v, &size) == ERROR_SUCCESS)
        return BARE_RGB(v & 255, (v >> 8) & 255, (v >> 16) & 255);   /* stored as 0xAABBGGRR */
    return BARE_RGB(0, 120, 212);
}

bool shell_reduced_motion(void) {
    BOOL on = TRUE;
    SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &on, 0);
    return !on;
}

/* Through Bare, so that BARE_CONTRAST can replace the system answer for captures. */
static BareContrast last_contrast;

bool shell_high_contrast(void) {
    return bare_system_contrast(&last_contrast);
}

const BareContrast *shell_contrast(void) { return &last_contrast; }

void shell_copy_paths(const wchar_t *const *paths, int count) {
    size_t chars = 1;
    for (int i = 0; i < count; i++) chars += wcslen(paths[i]) + 2;
    HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, chars * sizeof(wchar_t));
    if (!mem) return;
    wchar_t *w = GlobalLock(mem);
    size_t at = 0;
    for (int i = 0; i < count; i++) {
        size_t n = wcslen(paths[i]);
        memcpy(w + at, paths[i], n * sizeof(wchar_t));
        at += n;
        if (i + 1 < count) { w[at++] = L'\r'; w[at++] = L'\n'; }
    }
    w[at] = 0;
    GlobalUnlock(mem);
    if (OpenClipboard(NULL)) {
        EmptyClipboard();
        if (!SetClipboardData(CF_UNICODETEXT, mem)) GlobalFree(mem);
        CloseClipboard();
    } else {
        GlobalFree(mem);
    }
}

/* ---- lifetime --------------------------------------------------------------------------------- */

void shell_init(void) {
    void *l = NULL;
    if (SUCCEEDED(SHGetImageList(SHIL_EXTRALARGE, &iid_image_list, &l))) list48 = (HIMAGELIST)l;
    l = NULL;
    if (SUCCEEDED(SHGetImageList(SHIL_JUMBO, &iid_image_list, &l))) list256 = (HIMAGELIST)l;
    for (int i = 0; i < 26; i++) drive_icon_index[i] = -2;
    InitializeCriticalSection(&type_lock);
    type_event = CreateEventW(NULL, FALSE, FALSE, NULL);
    type_thread = CreateThread(NULL, 0, type_worker, NULL, 0, NULL);
    drive_event = CreateEventW(NULL, FALSE, FALSE, NULL);
    drive_thread = CreateThread(NULL, 0, drive_worker, NULL, 0, NULL);
}

void shell_quit(void) {
    if (drive_thread) {
        InterlockedExchange(&drive_stop, 1);
        SetEvent(drive_event);
        WaitForSingleObject(drive_thread, 2000);   /* a hung network drive: process exit ends it */
        CloseHandle(drive_thread);
    }
    if (drive_event) CloseHandle(drive_event);
    if (type_thread) {
        InterlockedExchange(&type_stop, 1);
        SetEvent(type_event);
        WaitForSingleObject(type_thread, 2000);
        CloseHandle(type_thread);
    }
    if (type_event) CloseHandle(type_event);
}

/* ---- the app's own icon ---------------------------------------------------------------------------- */

BareImage shell_brand(void) {
    static bool tried;
    static BareImage img;
    if (tried) return img;
    tried = true;
    HRSRC r = FindResourceW(NULL, MAKEINTRESOURCEW(2), MAKEINTRESOURCEW(10) /* RT_RCDATA */);
    HGLOBAL g = r ? LoadResource(NULL, r) : NULL;
    const void *bytes = g ? LockResource(g) : NULL;
    if (bytes) img = bare_image_from_memory(bytes, (int)SizeofResource(NULL, r));
    return img;
}
