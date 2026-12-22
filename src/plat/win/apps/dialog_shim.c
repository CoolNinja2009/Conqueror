/* dialog_shim.c: ConquerorDialog-<version>.dll, the Open and Save dialogs of other apps (docs/plans/m18-file-dialogs.md,
 * docs/notes/dialog-protocol.md). COM loads it into an app in the place of FileOpenDialog and FileSaveDialog.
 *
 * Each object wraps the real dialog of Windows. Each call goes to the real dialog and into a copy of the state. Only
 * Show is different: it starts "Conqueror.exe --picker --pipe <name>", sends the state and gets the result. Each failure
 * ends in Show of the real dialog, which has the same state. So an app never loses its dialog.
 *
 * The rules of this file: static CRT only, no thread, no lock during a call to the app, no window of its own, no other
 * Conqueror DLL. It must build for x64 and x86. */
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#define COBJMACROS
#include <windows.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <shlwapi.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <wchar.h>

#include "../../../json.h"

#ifndef __ImageBase
EXTERN_C IMAGE_DOS_HEADER __ImageBase;
#endif

static const CLSID CLSID_Open = { 0xDC1C5A9C, 0xE88A, 0x4DDE, { 0xA5, 0xA1, 0x60, 0xF8, 0x2A, 0x20, 0xAE, 0xF7 } };
static const CLSID CLSID_Save = { 0xC0B4E2F3, 0xBA21, 0x4773, { 0x8D, 0xBA, 0x33, 0x5E, 0xC9, 0x46, 0xEB, 0x8B } };

static volatile LONG g_objects;     /* objects and server locks */

/* ---- the trace (CONQUEROR_DIALOG_TRACE=<file>) ----------------------------------------------------------------- */

static void trace(const char *fmt, ...) {
    wchar_t file[MAX_PATH];
    DWORD n = GetEnvironmentVariableW(L"CONQUEROR_DIALOG_TRACE", file, MAX_PATH);
    if (!n || n >= MAX_PATH) return;
    char line[1200];
    int k = snprintf(line, sizeof line, "%lu %lu ", GetCurrentProcessId(), GetTickCount());
    va_list ap;
    va_start(ap, fmt);
    int m = vsnprintf(line + k, sizeof line - (size_t)k - 2, fmt, ap);
    va_end(ap);
    k = m < 0 ? k : k + m > (int)sizeof line - 3 ? (int)sizeof line - 3 : k + m;
    line[k++] = '\r';
    line[k++] = '\n';
    HANDLE h = CreateFileW(file, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_ALWAYS, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) return;
    DWORD put;
    WriteFile(h, line, (DWORD)k, &put, NULL);
    CloseHandle(h);
}

/* ---- small helpers --------------------------------------------------------------------------------------------- */

static wchar_t *dup_w(const wchar_t *s) {
    if (!s) return NULL;
    size_t n = wcslen(s) + 1;
    wchar_t *d = malloc(n * sizeof *d);
    if (d) memcpy(d, s, n * sizeof *d);
    return d;
}

static bool set_w(wchar_t **dst, const wchar_t *s) {
    wchar_t *d = dup_w(s ? s : L"");
    if (!d) return false;
    free(*dst);
    *dst = d;
    return true;
}

static wchar_t *from_u8(const char *s) {
    if (!s) return NULL;
    int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, NULL, 0);
    wchar_t *w = n > 0 ? malloc((size_t)n * sizeof *w) : NULL;
    if (w) MultiByteToWideChar(CP_UTF8, 0, s, -1, w, n);
    return w;
}

static HRESULT co_str(const wchar_t *s, LPWSTR *out) {
    if (!out) return E_POINTER;
    *out = NULL;
    return SHStrDupW(s ? s : L"", out);
}

/* The path of a shell item: a file system path, or its parsing name ("::{...}"). */
static wchar_t *item_path(IShellItem *it) {
    LPWSTR s = NULL;
    if (!it) return NULL;
    if (FAILED(IShellItem_GetDisplayName(it, SIGDN_FILESYSPATH, &s)) &&
        FAILED(IShellItem_GetDisplayName(it, SIGDN_DESKTOPABSOLUTEPARSING, &s))) return NULL;
    wchar_t *d = dup_w(s);
    CoTaskMemFree(s);
    return d;
}

/* A shell item for a path of the picker. The path can be the name of a file that does not exist (Save). */
static HRESULT make_item(const wchar_t *path, IShellItem **out) {
    *out = NULL;
    if (!wcsncmp(path, L"\\\\?\\UNC\\", 8)) return E_INVALIDARG;   /* the picker removes this prefix */
    if (!wcsncmp(path, L"\\\\?\\", 4)) path += 4;                  /* apps do not know it */
    HRESULT hr = SHCreateItemFromParsingName(path, NULL, &IID_IShellItem, (void **)out);
    if (SUCCEEDED(hr)) return hr;
    IBindCtx *bc = NULL;
    if (FAILED(CreateBindCtx(0, &bc))) return hr;
    BIND_OPTS bo = { sizeof bo, 0, STGM_CREATE, 0 };
    IBindCtx_SetBindOptions(bc, &bo);
    hr = SHCreateItemFromParsingName(path, bc, &IID_IShellItem, (void **)out);
    IBindCtx_Release(bc);
    return hr;
}

/* The target of a shortcut file, as the real dialog gives it (not with FOS_NODEREFERENCELINKS). */
static wchar_t *link_target(const wchar_t *path) {
    const wchar_t *dot = wcsrchr(path, L'.');
    if (!dot || _wcsicmp(dot, L".lnk")) return NULL;
    IShellLinkW *sl = NULL;
    wchar_t to[MAX_PATH * 4] = L"";
    if (FAILED(CoCreateInstance(&CLSID_ShellLink, NULL, CLSCTX_INPROC_SERVER, &IID_IShellLinkW, (void **)&sl))) return NULL;
    IPersistFile *pf = NULL;
    if (SUCCEEDED(IShellLinkW_QueryInterface(sl, &IID_IPersistFile, (void **)&pf))) {
        if (SUCCEEDED(IPersistFile_Load(pf, path, STGM_READ))) IShellLinkW_GetPath(sl, to, MAX_PATH * 4, NULL, 0);
        IPersistFile_Release(pf);
    }
    IShellLinkW_Release(sl);
    return to[0] && GetFileAttributesW(to) != INVALID_FILE_ATTRIBUTES ? dup_w(to) : NULL;
}

/* A text that grows, for the JSON messages. */
typedef struct Buf { char *p; size_t n, cap; bool bad; } Buf;

static void put(Buf *b, const char *s, size_t n) {
    if (b->bad) return;
    if (b->n + n + 1 > b->cap) {
        size_t cap = (b->cap ? b->cap * 2 : 1024) + n;
        char *p = realloc(b->p, cap);
        if (!p) { b->bad = true; return; }
        b->p = p;
        b->cap = cap;
    }
    memcpy(b->p + b->n, s, n);
    b->n += n;
    b->p[b->n] = 0;
}
static void puts_(Buf *b, const char *s) { put(b, s, strlen(s)); }
static void put_num(Buf *b, const char *key, long long v) {
    char t[96];
    put(b, t, (size_t)snprintf(t, sizeof t, ",\"%s\":%lld", key, v));
}
static void put_text(Buf *b, const wchar_t *w) {
    puts_(b, "\"");
    int n = w ? WideCharToMultiByte(CP_UTF8, 0, w, -1, NULL, 0, NULL, NULL) : 0;
    char *u = n > 0 ? malloc((size_t)n) : NULL;
    if (u) {
        WideCharToMultiByte(CP_UTF8, 0, w, -1, u, n, NULL, NULL);
        for (const char *s = u; *s; s++) {
            char t[8];
            if (*s == '"' || *s == '\\') { t[0] = '\\'; t[1] = *s; put(b, t, 2); }
            else if ((unsigned char)*s < 32) put(b, t, (size_t)snprintf(t, sizeof t, "\\u%04x", (unsigned)(unsigned char)*s));
            else put(b, s, 1);
        }
        free(u);
    } else if (n > 0) b->bad = true;
    puts_(b, "\"");
}
static void put_str(Buf *b, const char *key, const wchar_t *w) {
    if (!w) return;
    puts_(b, ",\"");
    puts_(b, key);
    puts_(b, "\":");
    put_text(b, w);
}

/* ---- the object ------------------------------------------------------------------------------------------------ */

typedef enum CtlKind { CTL_MENU, CTL_BUTTON, CTL_COMBO, CTL_RADIO, CTL_CHECK, CTL_EDIT, CTL_SEPARATOR, CTL_TEXT, CTL_GROUP, CTL_OPENDROP } CtlKind;
static const char *const ctl_words[] = { "menu", "button", "combo", "radio", "check", "edit", "separator", "text", "group", "open" };

typedef struct CtlItem { DWORD id, state; wchar_t *label; } CtlItem;
typedef struct Ctl {
    CtlKind kind;
    DWORD id, group;           /* group: the id of its visual group, or 0 */
    DWORD state;               /* CDCONTROLSTATEF */
    wchar_t *label, *text;     /* text: the text of an edit box */
    bool checked, prominent;
    DWORD selected;            /* the id of the selected item, or (DWORD)-1 */
    CtlItem *items;
    int n_items;
} Ctl;

typedef struct Sink { IFileDialogEvents *ev; IFileDialogControlEvents *ctl; DWORD cookie; } Sink;
typedef struct Shim Shim;
typedef struct Slot { const void *vtbl; Shim *self; } Slot;   /* one COM interface pointer */
enum { IF_MAIN, IF_DIALOG2, IF_CUSTOM, IF_WINDOW, IF_COUNT };

struct Shim {
    Slot slot[IF_COUNT];
    volatile LONG refs;
    bool save;
    bool foreign;              /* the app has a pointer of the real dialog, or uses a part that the picker does not have */
    IFileDialog *real;
    IFileOpenDialog *real_open;
    IFileSaveDialog *real_save;
    IFileDialog2 *real2;
    IFileDialogCustomize *real_custom;
    /* the copy of the state */
    wchar_t *title, *ok, *cancel, *label, *name, *ext;
    COMDLG_FILTERSPEC *types;
    UINT n_types, type;        /* type: from 1 */
    DWORD options;
    bool options_known;
    wchar_t *folder, *def_folder;
    int name_rev, folder_rev, type_rev;
    GUID client;
    bool has_client, forget;
    struct { wchar_t *path; bool top; } *places;
    int n_places;
    Ctl *ctls;
    int n_ctls;
    DWORD group;               /* the open visual group */
    Sink *sinks;
    int n_sinks;
    /* Show */
    bool showing, dirty, closing;
    HRESULT close_hr;
    HWND owner;
    HANDLE pipe;
    IShellItem *cur_folder;
    IShellItem **picked;       /* the selection during Show, and the result after it */
    int n_picked;
    bool have_result;
};

static Shim *of(void *p) { return ((Slot *)p)->self; }
static IFileDialog *me(Shim *s) { return (IFileDialog *)&s->slot[IF_MAIN]; }

static void drop_picked(Shim *s) {
    for (int i = 0; i < s->n_picked; i++) if (s->picked[i]) IShellItem_Release(s->picked[i]);
    free(s->picked);
    s->picked = NULL;
    s->n_picked = 0;
}

static void ctl_free_items(Ctl *c) {
    for (int i = 0; i < c->n_items; i++) free(c->items[i].label);
    free(c->items);
    c->items = NULL;
    c->n_items = 0;
}

static void free_types(Shim *s) {
    for (UINT i = 0; i < s->n_types; i++) { free((void *)s->types[i].pszName); free((void *)s->types[i].pszSpec); }
    free(s->types);
    s->types = NULL;
    s->n_types = 0;
}

static void destroy(Shim *s) {
    drop_picked(s);
    if (s->cur_folder) IShellItem_Release(s->cur_folder);
    for (int i = 0; i < s->n_sinks; i++) {
        if (s->sinks[i].ctl) IFileDialogControlEvents_Release(s->sinks[i].ctl);
        IFileDialogEvents_Release(s->sinks[i].ev);
    }
    free(s->sinks);
    for (int i = 0; i < s->n_ctls; i++) { ctl_free_items(&s->ctls[i]); free(s->ctls[i].label); free(s->ctls[i].text); }
    free(s->ctls);
    for (int i = 0; i < s->n_places; i++) free(s->places[i].path);
    free(s->places);
    free_types(s);
    free(s->title); free(s->ok); free(s->cancel); free(s->label); free(s->name); free(s->ext);
    free(s->folder); free(s->def_folder);
    if (s->real_custom) IFileDialogCustomize_Release(s->real_custom);
    if (s->real2) IFileDialog2_Release(s->real2);
    if (s->real_open) IFileOpenDialog_Release(s->real_open);
    if (s->real_save) IFileSaveDialog_Release(s->real_save);
    if (s->real) IFileDialog_Release(s->real);
    free(s);
    InterlockedDecrement(&g_objects);
}

/* ---- IUnknown --------------------------------------------------------------------------------------------------- */

static ULONG STDMETHODCALLTYPE sh_addref(void *p) { return (ULONG)InterlockedIncrement(&of(p)->refs); }
static ULONG STDMETHODCALLTYPE sh_release(void *p) {
    Shim *s = of(p);
    LONG n = InterlockedDecrement(&s->refs);
    if (!n) destroy(s);
    return (ULONG)n;
}

static HRESULT STDMETHODCALLTYPE sh_qi(void *p, REFIID iid, void **out) {
    Shim *s = of(p);
    if (!out) return E_POINTER;
    *out = NULL;
    int k = -1;
    if (IsEqualIID(iid, &IID_IUnknown) || IsEqualIID(iid, &IID_IModalWindow) || IsEqualIID(iid, &IID_IFileDialog) ||
        IsEqualIID(iid, s->save ? &IID_IFileSaveDialog : &IID_IFileOpenDialog)) k = IF_MAIN;
    else if (IsEqualIID(iid, &IID_IFileDialog2) && s->real2) k = IF_DIALOG2;
    else if (IsEqualIID(iid, &IID_IFileDialogCustomize) && s->real_custom) k = IF_CUSTOM;
    else if (IsEqualIID(iid, &IID_IOleWindow)) k = IF_WINDOW;
    if (k >= 0) {
        InterlockedIncrement(&s->refs);
        *out = &s->slot[k];
        return S_OK;
    }
    HRESULT hr = IFileDialog_QueryInterface(s->real, iid, out);
    wchar_t g[40] = L"";
    StringFromGUID2(iid, g, 40);
    trace("qi %ls -> 0x%08lx", g, (unsigned long)hr);
    if (SUCCEEDED(hr)) s->foreign = true;   /* the app can now change the real dialog and we do not see it */
    return hr;
}

/* ---- the events of the app -------------------------------------------------------------------------------------- */

/* Calls the sinks. The app can call Unadvise in an event, so each sink is held. */
#define EACH_SINK(code)                                                                                              \
    for (int i_ = 0; i_ < s->n_sinks; i_++) {                                                                        \
        IFileDialogEvents *ev = s->sinks[i_].ev;                                                                     \
        IFileDialogControlEvents *ce = s->sinks[i_].ctl;                                                             \
        IFileDialogEvents_AddRef(ev);                                                                                \
        if (ce) IFileDialogControlEvents_AddRef(ce);                                                                 \
        code;                                                                                                        \
        if (ce) IFileDialogControlEvents_Release(ce);                                                                \
        IFileDialogEvents_Release(ev);                                                                               \
    }

/* ---- the registry: apps that failed or that the user excluded ---------------------------------------------------- */

#define APPS_KEY L"Software\\Conqueror\\Dialogs\\Apps"
#define APP_EXCLUDED 0x80000000u   /* the user put it on the list */
#define APP_FAILURES 2

static DWORD app_value(void) {
    wchar_t exe[MAX_PATH * 2];
    DWORD v = 0, n = sizeof v;
    if (!GetModuleFileNameW(NULL, exe, MAX_PATH * 2)) return 0;
    if (RegGetValueW(HKEY_CURRENT_USER, APPS_KEY, exe, RRF_RT_REG_DWORD, NULL, &v, &n) != ERROR_SUCCESS) return 0;
    return v;
}

static void app_result(bool failed) {
    wchar_t exe[MAX_PATH * 2];
    DWORD v = app_value();
    if ((!failed && !v) || (v & APP_EXCLUDED) || !GetModuleFileNameW(NULL, exe, MAX_PATH * 2)) return;
    HKEY h;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, APPS_KEY, 0, NULL, 0, KEY_SET_VALUE, NULL, &h, NULL) != ERROR_SUCCESS) return;
    v++;
    if (failed) RegSetValueExW(h, exe, 0, REG_DWORD, (const BYTE *)&v, sizeof v);
    else RegDeleteValueW(h, exe);
    RegCloseKey(h);
}

/* ---- the messages ------------------------------------------------------------------------------------------------ */

static void put_state(Shim *s, Buf *b) {
    put_num(b, "options", s->options);
    put_str(b, "title", s->title);
    put_str(b, "ok", s->ok);
    put_str(b, "cancel", s->cancel);
    put_str(b, "label", s->label);
    put_str(b, "name", s->name);
    put_num(b, "name_rev", s->name_rev);
    put_str(b, "ext", s->ext);
    put_num(b, "index", s->type);
    put_num(b, "type_rev", s->type_rev);
    put_str(b, "folder", s->folder);
    put_num(b, "folder_rev", s->folder_rev);
    puts_(b, ",\"types\":[");
    for (UINT i = 0; i < s->n_types; i++) {
        puts_(b, i ? ",[" : "[");
        put_text(b, s->types[i].pszName);
        puts_(b, ",");
        put_text(b, s->types[i].pszSpec);
        puts_(b, "]");
    }
    puts_(b, "],\"controls\":[");
    for (int i = 0; i < s->n_ctls; i++) {
        Ctl *c = &s->ctls[i];
        puts_(b, i ? ",{\"kind\":\"" : "{\"kind\":\"");
        puts_(b, ctl_words[c->kind]);
        puts_(b, "\"");
        put_num(b, "id", c->id);
        put_num(b, "group", c->group);
        put_num(b, "state", c->state);
        put_num(b, "on", c->checked);
        put_num(b, "selected", c->selected);
        put_num(b, "prominent", c->prominent);
        put_str(b, "label", c->label);
        put_str(b, "text", c->text);
        puts_(b, ",\"items\":[");
        for (int j = 0; j < c->n_items; j++) {
            puts_(b, j ? ",{\"x\":0" : "{\"x\":0");
            put_num(b, "id", c->items[j].id);
            put_num(b, "state", c->items[j].state);
            put_str(b, "label", c->items[j].label);
            puts_(b, "}");
        }
        puts_(b, "]}");
    }
    puts_(b, "]");
}

/* Writes one message: the length (4 bytes) and the text. */
static bool send_buf(HANDLE pipe, Buf *b) {
    bool ok = !b->bad && b->n;
    if (ok) {
        uint32_t len = (uint32_t)b->n;
        char *all = malloc(b->n + 4);
        ok = all != NULL;
        if (ok) {
            memcpy(all, &len, 4);
            memcpy(all + 4, b->p, b->n);
            OVERLAPPED ov = { 0 };
            ov.hEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
            DWORD done = 0;
            ok = ov.hEvent && (WriteFile(pipe, all, len + 4, NULL, &ov) || GetLastError() == ERROR_IO_PENDING);
            if (ok && WaitForSingleObject(ov.hEvent, 5000) != WAIT_OBJECT_0) CancelIoEx(pipe, &ov);
            if (ok) ok = GetOverlappedResult(pipe, &ov, &done, TRUE) && done == len + 4;
            if (ov.hEvent) CloseHandle(ov.hEvent);
            free(all);
        }
    }
    free(b->p);
    memset(b, 0, sizeof *b);
    return ok;
}

static bool send_state(Shim *s) {
    Buf b = { 0 };
    puts_(&b, "{\"type\":\"state\"");
    put_state(s, &b);
    puts_(&b, "}");
    s->dirty = false;
    return send_buf(s->pipe, &b);
}

/* The answer to an event. r: 1 yes, 0 no; for "overwrite" an FDE_OVERWRITE_RESPONSE. */
static bool send_answer(Shim *s, const JsonNode *m, int r) {
    if (s->dirty && !send_state(s)) return false;
    char t[96];
    Buf b = { 0 };
    puts_(&b, "{\"type\":\"answer\"");
    snprintf(t, sizeof t, ",\"id\":%lld,\"r\":%d}", (long long)json_get_num(m, "id", 0), r);
    puts_(&b, t);
    return send_buf(s->pipe, &b);
}

static bool send_open(Shim *s) {
    Buf b = { 0 };
    wchar_t exe[MAX_PATH * 2] = L"", guid[40] = L"";
    GetModuleFileNameW(NULL, exe, MAX_PATH * 2);
    if (s->has_client) StringFromGUID2(&s->client, guid, 40);
    puts_(&b, "{\"type\":\"open\",\"v\":1,\"mode\":");
    puts_(&b, s->save ? "\"save\"" : "\"open\"");
    put_state(s, &b);
    put_str(&b, "default_folder", s->def_folder);
    put_num(&b, "owner", (long long)(intptr_t)s->owner);
    put_str(&b, "app", exe);
    put_str(&b, "client", guid);
    put_num(&b, "forget", s->forget);
    puts_(&b, ",\"places\":[");
    for (int i = 0; i < s->n_places; i++) {
        if (i) puts_(&b, ",");
        put_text(&b, s->places[i].path);
    }
    puts_(&b, "]}");
    s->dirty = false;
    return send_buf(s->pipe, &b);
}

/* ---- Show -------------------------------------------------------------------------------------------------------- */

typedef enum End { END_NONE, END_OK, END_CANCEL, END_CLOSE, END_BROKEN } End;

static Ctl *ctl_find(Shim *s, DWORD id) {
    for (int i = 0; i < s->n_ctls; i++) if (s->ctls[i].id == id && s->ctls[i].kind != CTL_SEPARATOR) return &s->ctls[i];
    return NULL;
}

/* The paths of a message to shell items. */
static bool take_paths(Shim *s, const JsonNode *m, bool links) {
    const JsonNode *a = json_get(m, "paths");
    int n = a && a->type == JSON_ARRAY ? a->count : 0;
    IShellItem **items = n ? calloc((size_t)n, sizeof *items) : NULL;
    int k = 0;
    if (n && !items) return false;
    for (const JsonNode *p = n ? a->child : NULL; p; p = p->next) {
        wchar_t *w = from_u8(json_str(p));
        wchar_t *to = w && links ? link_target(w) : NULL;
        bool ok = w && SUCCEEDED(make_item(to ? to : w, &items[k]));
        free(to);
        free(w);
        if (ok) k++;
        else if (links) {   /* the result: each item must be there */
            while (k) IShellItem_Release(items[--k]);
            free(items);
            return false;
        }
    }
    drop_picked(s);
    s->picked = items;
    s->n_picked = k;
    return true;
}

static void take_name(Shim *s, const JsonNode *m) {
    wchar_t *w = from_u8(json_get_str(m, "name"));
    if (w) { free(s->name); s->name = w; }
}

/* The values of the controls that the user can change. */
static void take_controls(Shim *s, const JsonNode *m) {
    const JsonNode *a = json_get(m, "controls");
    for (const JsonNode *p = a && a->type == JSON_ARRAY ? a->child : NULL; p; p = p->next) {
        Ctl *c = ctl_find(s, (DWORD)json_get_num(p, "id", 0));
        if (!c) continue;
        c->checked = json_get_num(p, "on", 0) != 0;
        c->selected = (DWORD)json_get_num(p, "selected", 4294967295.0);
        wchar_t *w = from_u8(json_get_str(p, "text"));
        if (w) { free(c->text); c->text = w; }
    }
}

/* True when a process has the file open and does not share it for a write. */
static bool share_violation(const wchar_t *path) {
    HANDLE h = CreateFileW(path, GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, 0, NULL);
    if (h != INVALID_HANDLE_VALUE) { CloseHandle(h); return false; }
    return GetLastError() == ERROR_SHARING_VIOLATION;
}

static void focus_owner(Shim *s) {
    if (s->owner && IsWindow(s->owner)) SetForegroundWindow(s->owner);
}

/* One message of the picker. Answers it, and tells if the dialog ends. */
static End handle(Shim *s, const JsonNode *m, bool *ready, HWND off) {
    const char *t = json_get_str(m, "type");
    if (!t) return END_NONE;
    if (strcmp(t, "text")) trace("event %s", t);
    int r = 1;
    if (!strcmp(t, "ready")) { *ready = true; return END_NONE; }
    if (!strcmp(t, "cancel")) {
        if (off) EnableWindow(off, TRUE);
        return END_CANCEL;
    }
    if (!strcmp(t, "folder")) {
        wchar_t *w = from_u8(json_get_str(m, "path"));
        IShellItem *it = NULL;
        if (w && SUCCEEDED(make_item(w, &it))) {
            HRESULT stop = S_OK;
            EACH_SINK(HRESULT h = IFileDialogEvents_OnFolderChanging(ev, me(s), it);
                      if (FAILED(h) && h != E_NOTIMPL) stop = h);
            if (FAILED(stop)) { r = 0; IShellItem_Release(it); }
            else {
                if (s->cur_folder) IShellItem_Release(s->cur_folder);
                s->cur_folder = it;
                EACH_SINK(IFileDialogEvents_OnFolderChange(ev, me(s)));
            }
        }
        free(w);
    } else if (!strcmp(t, "selection")) {
        take_paths(s, m, false);
        take_name(s, m);
        EACH_SINK(IFileDialogEvents_OnSelectionChange(ev, me(s)));
    } else if (!strcmp(t, "type")) {
        s->type = (UINT)json_get_num(m, "index", s->type);
        EACH_SINK(IFileDialogEvents_OnTypeChange(ev, me(s)));
    } else if (!strcmp(t, "text")) {   /* the user typed: the name and the edit boxes, with no event */
        take_name(s, m);
        take_controls(s, m);
        return END_NONE;
    } else if (!strcmp(t, "overwrite")) {
        take_name(s, m);
        take_controls(s, m);
        FDE_OVERWRITE_RESPONSE o = FDEOR_DEFAULT;
        if (take_paths(s, m, false) && s->n_picked)
            EACH_SINK(FDE_OVERWRITE_RESPONSE x = FDEOR_DEFAULT;
                      if (SUCCEEDED(IFileDialogEvents_OnOverwrite(ev, me(s), s->picked[0], &x)) && x != FDEOR_DEFAULT) o = x);
        r = (int)o;
    } else if (!strcmp(t, "accept")) {
        take_name(s, m);
        take_controls(s, m);
        s->type = (UINT)json_get_num(m, "index", s->type);
        bool ok = take_paths(s, m, !(s->options & FOS_NODEREFERENCELINKS) && !s->save) && s->n_picked > 0;
        if (!ok) r = 0;
        if (ok && s->save && (s->options & FOS_SHAREAWARE)) {
            wchar_t *w = item_path(s->picked[0]);
            if (w && share_violation(w)) {
                FDE_SHAREVIOLATION_RESPONSE v = FDESVR_DEFAULT;
                EACH_SINK(FDE_SHAREVIOLATION_RESPONSE x = FDESVR_DEFAULT;
                          if (SUCCEEDED(IFileDialogEvents_OnShareViolation(ev, me(s), s->picked[0], &x)) && x != FDESVR_DEFAULT) v = x);
                if (v != FDESVR_ACCEPT) r = v == FDESVR_DEFAULT ? 2 : 0;   /* 2: the picker tells the user */
            }
            free(w);
        }
        if (r == 1) {
            s->have_result = true;   /* GetResult works in OnFileOk */
            HRESULT stop = S_OK;
            EACH_SINK(HRESULT h = IFileDialogEvents_OnFileOk(ev, me(s));
                      if (h != S_OK && h != E_NOTIMPL) stop = S_FALSE);
            if (stop != S_OK) { r = 0; s->have_result = false; }
        }
        if (r == 1 && !s->closing) {
            if (off) EnableWindow(off, TRUE);   /* before the picker goes, so Windows activates the app and no other window */
            send_answer(s, m, 1);
            return END_OK;
        }
    } else if (!strcmp(t, "ctl_item")) {
        DWORD id = (DWORD)json_get_num(m, "ctl", 0), item = (DWORD)json_get_num(m, "item", 0);
        Ctl *c = ctl_find(s, id);
        if (c && c->kind != CTL_MENU) c->selected = item;
        EACH_SINK(if (ce) IFileDialogControlEvents_OnItemSelected(ce, (IFileDialogCustomize *)&s->slot[IF_CUSTOM], id, item));
    } else if (!strcmp(t, "ctl_button")) {
        DWORD id = (DWORD)json_get_num(m, "ctl", 0);
        take_controls(s, m);
        EACH_SINK(if (ce) IFileDialogControlEvents_OnButtonClicked(ce, (IFileDialogCustomize *)&s->slot[IF_CUSTOM], id));
    } else if (!strcmp(t, "ctl_check")) {
        DWORD id = (DWORD)json_get_num(m, "ctl", 0);
        BOOL on = json_get_num(m, "on", 0) != 0;
        Ctl *c = ctl_find(s, id);
        if (c) c->checked = on != FALSE;
        EACH_SINK(if (ce) IFileDialogControlEvents_OnCheckButtonToggled(ce, (IFileDialogCustomize *)&s->slot[IF_CUSTOM], id, on));
    } else if (!strcmp(t, "ctl_active")) {
        DWORD id = (DWORD)json_get_num(m, "ctl", 0);
        EACH_SINK(if (ce) IFileDialogControlEvents_OnControlActivating(ce, (IFileDialogCustomize *)&s->slot[IF_CUSTOM], id));
    } else {
        return END_NONE;
    }
    if (s->closing) {
        Buf b = { 0 };
        puts_(&b, "{\"type\":\"close\"}");
        send_buf(s->pipe, &b);
        return END_CLOSE;
    }
    return send_answer(s, m, r) ? END_NONE : END_BROKEN;
}

/* Handles the window messages of the thread. False: WM_QUIT came (it goes back to the queue at the end). */
static bool pump(int *quit) {
    MSG m;
    while (PeekMessageW(&m, NULL, 0, 0, PM_REMOVE)) {
        if (m.message == WM_QUIT) { *quit = (int)m.wParam; return false; }
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }
    return true;
}

/* Conqueror.exe next to this DLL. */
static bool picker_exe(wchar_t *out, DWORD cap) {
    DWORD n = GetEnvironmentVariableW(L"CONQUEROR_DIALOG_EXE", out, cap);   /* for the tests */
    if (n && n < cap) return true;
    n = GetModuleFileNameW((HMODULE)&__ImageBase, out, cap);
    wchar_t *slash = n && n < cap - 16 ? wcsrchr(out, L'\\') : NULL;
    if (!slash) return false;
    wcscpy(slash + 1, L"Conqueror.exe");
    return GetFileAttributesW(out) != INVALID_FILE_ATTRIBUTES;
}

/* Starts the picker and opens its pipe. NULL when it does not answer in time. */
static HANDLE start_picker(PROCESS_INFORMATION *pi) {
    wchar_t exe[MAX_PATH * 2], cmd[MAX_PATH * 2 + 160], name[120];
    DWORD session = 0;
    GUID g;
    if (!picker_exe(exe, MAX_PATH * 2) || FAILED(CoCreateGuid(&g))) return NULL;
    ProcessIdToSessionId(GetCurrentProcessId(), &session);
    swprintf(name, 120, L"\\\\.\\pipe\\ConquerorDialog-%lu-%08lx%04x%04x%02x%02x%02x%02x", session, g.Data1, g.Data2, g.Data3,
             g.Data4[4], g.Data4[5], g.Data4[6], g.Data4[7]);
    swprintf(cmd, MAX_PATH * 2 + 160, L"\"%ls\" --picker --pipe %ls", exe, name);
    STARTUPINFOW si = { sizeof si };
    wchar_t dir[MAX_PATH];
    if (!GetSystemDirectoryW(dir, MAX_PATH)) return NULL;   /* the picker must not hold the folder of the app */
    if (!CreateProcessW(exe, cmd, NULL, NULL, FALSE, 0, NULL, dir, &si, pi)) return NULL;
    AllowSetForegroundWindow(pi->dwProcessId);
    ULONGLONG until = GetTickCount64() + 6000;
    for (;;) {
        HANDLE h = CreateFileW(name, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING,
                               FILE_FLAG_OVERLAPPED | SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION, NULL);
        if (h != INVALID_HANDLE_VALUE) {
            ULONG server = 0;
            if (GetNamedPipeServerProcessId(h, &server) && server == pi->dwProcessId) return h;
            CloseHandle(h);   /* another process has the name */
            return NULL;
        }
        if (GetTickCount64() > until || WaitForSingleObject(pi->hProcess, 8) != WAIT_TIMEOUT) return NULL;
    }
}

static bool usable(Shim *s) {
    wchar_t v[8], exe[MAX_PATH * 2];
    if (GetEnvironmentVariableW(L"CONQUEROR_NO_DIALOG", v, 8) && v[0] == L'1') { trace("windows: switched off"); return false; }
    if (s->foreign) { trace("windows: foreign"); return false; }
    if (s->options & FOS_ALLNONSTORAGEITEMS) { trace("windows: items that are not files"); return false; }
    DWORD a = app_value();
    if ((a & APP_EXCLUDED) || a >= APP_FAILURES) { trace("windows: excluded app"); return false; }
    if (!picker_exe(exe, MAX_PATH * 2)) { trace("windows: no picker"); return false; }
    return true;
}

static End run_picker(Shim *s, HWND off, int *quit) {
    PROCESS_INFORMATION pi = { 0 };
    ULONGLONG t0 = GetTickCount64();
    End end = END_BROKEN;
    s->pipe = start_picker(&pi);
    trace("picker pipe %s after %llu ms", s->pipe ? "open" : "missing", GetTickCount64() - t0);
    char *in = NULL;
    size_t have = 0, cap = 0;
    OVERLAPPED ov = { 0 };
    ov.hEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
    bool ready = false, pending = false;
    if (s->pipe && ov.hEvent && send_open(s)) {
        end = END_NONE;
        while (end == END_NONE) {
            if (!pending) {
                if (cap < have + 65536) {
                    char *p = realloc(in, have + 131072);
                    if (!p) { end = END_BROKEN; break; }
                    in = p;
                    cap = have + 131072;
                }
                ResetEvent(ov.hEvent);
                if (!ReadFile(s->pipe, in + have, 65536, NULL, &ov) && GetLastError() != ERROR_IO_PENDING) { end = END_BROKEN; break; }
                pending = true;
            }
            DWORD wait = ready ? INFINITE : 500;
            DWORD w = MsgWaitForMultipleObjectsEx(1, &ov.hEvent, wait, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
            if (!ready && GetTickCount64() - t0 > 12000) { trace("picker not ready"); end = END_BROKEN; break; }
            if (w == WAIT_OBJECT_0) {
                DWORD got = 0;
                pending = false;
                if (!GetOverlappedResult(s->pipe, &ov, &got, FALSE) || !got) { end = END_BROKEN; break; }
                have += got;
                while (end == END_NONE && have >= 4) {
                    uint32_t len;
                    memcpy(&len, in, 4);
                    if (len > 64u << 20) { end = END_BROKEN; break; }
                    if (have < 4 + (size_t)len) break;
                    JsonNode *m = json_parse(in + 4, len);
                    memmove(in, in + 4 + len, have - 4 - len);
                    have -= 4 + (size_t)len;
                    bool was = ready;
                    if (m) end = handle(s, m, &ready, off);
                    if (ready && !was) trace("picker ready after %llu ms", GetTickCount64() - t0);
                    json_free(m);
                }
            } else if (w == WAIT_OBJECT_0 + 1) {
                if (!pump(quit)) end = END_CLOSE;
                else if (s->closing) end = END_CLOSE;
                else if (s->dirty) send_state(s);   /* the app changed something in a timer of its own */
            } else if (w == WAIT_FAILED) end = END_BROKEN;
        }
    }
    if (pending) {
        DWORD got;
        CancelIoEx(s->pipe, &ov);
        GetOverlappedResult(s->pipe, &ov, &got, TRUE);
    }
    if (ov.hEvent) CloseHandle(ov.hEvent);
    free(in);
    if (s->pipe) CloseHandle(s->pipe);   /* the picker ends when its pipe breaks */
    s->pipe = NULL;
    if (pi.hProcess) {
        if (end == END_BROKEN && !ready) TerminateProcess(pi.hProcess, 3);   /* it did not show: do not let it show later */
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    }
    return end;
}

static int fault_filter(DWORD code) {
    return code == EXCEPTION_ACCESS_VIOLATION || code == EXCEPTION_IN_PAGE_ERROR || code == EXCEPTION_ILLEGAL_INSTRUCTION ||
           code == EXCEPTION_INT_DIVIDE_BY_ZERO || code == EXCEPTION_DATATYPE_MISALIGNMENT ? EXCEPTION_EXECUTE_HANDLER
                                                                                          : EXCEPTION_CONTINUE_SEARCH;
}

static HRESULT STDMETHODCALLTYPE sh_show(void *p, HWND hwnd) {
    Shim *s = of(p);
    if (s->showing) return HRESULT_FROM_WIN32(ERROR_BUSY);
    if (!s->options_known) {
        FILEOPENDIALOGOPTIONS o = 0;
        if (SUCCEEDED(IFileDialog_GetOptions(s->real, &o))) s->options = o;
        s->options_known = true;
    }
    s->have_result = false;
    if (!usable(s)) return IFileDialog_Show(s->real, hwnd);
    InterlockedIncrement(&s->refs);   /* the app can release us in an event */
    HWND top = hwnd ? hwnd : GetActiveWindow();
    if (top) top = GetAncestor(top, GA_ROOT);
    HWND off = top && IsWindowEnabled(top) ? top : NULL;
    s->owner = top;
    s->showing = true;
    s->closing = false;
    drop_picked(s);
    if (off) EnableWindow(off, FALSE);
    int quit = -1;
    End end = END_BROKEN;
    __try {
        end = run_picker(s, off, &quit);
    } __except (fault_filter(GetExceptionCode())) {
        trace("fault 0x%08lx", (unsigned long)GetExceptionCode());
        end = END_BROKEN;
    }
    s->showing = false;
    if (off) EnableWindow(off, TRUE);
    if (end != END_BROKEN) focus_owner(s);
    HRESULT hr;
    if (end == END_OK) hr = S_OK;
    else if (end == END_CLOSE && quit == -1) hr = s->close_hr;
    else hr = HRESULT_FROM_WIN32(ERROR_CANCELLED);
    if (hr != S_OK) { drop_picked(s); s->have_result = false; }
    trace("end %d hr 0x%08lx", (int)end, (unsigned long)hr);
    if (quit != -1) PostQuitMessage(quit);
    app_result(end == END_BROKEN);
    if (end == END_BROKEN) {
        /* the app and the user must still get a dialog. The real one has all the settings of the app. */
        if (s->name) IFileDialog_SetFileName(s->real, s->name);
        hr = IFileDialog_Show(s->real, hwnd);
    } else if (hr == S_OK && s->picked && !(s->options & FOS_DONTADDTORECENT)) {
        for (int i = 0; i < s->n_picked && i < 10; i++) {
            PIDLIST_ABSOLUTE id = NULL;
            if (!s->save && SUCCEEDED(SHGetIDListFromObject((IUnknown *)s->picked[i], &id))) {
                SHAddToRecentDocs(SHARD_PIDL, id);
                CoTaskMemFree(id);
            }
        }
    }
    sh_release(p);
    return hr;
}

/* ---- IFileDialog ------------------------------------------------------------------------------------------------- */

#define FWD(call) do { HRESULT hr_ = call; if (FAILED(hr_)) return hr_; } while (0)
#define CHANGED(s) ((s)->dirty = true)

static HRESULT STDMETHODCALLTYPE sh_set_types(void *p, UINT n, const COMDLG_FILTERSPEC *f) {
    Shim *s = of(p);
    FWD(IFileDialog_SetFileTypes(s->real, n, f));
    free_types(s);
    s->types = calloc(n ? n : 1, sizeof *s->types);
    if (!s->types) { s->foreign = true; return S_OK; }
    for (UINT i = 0; i < n; i++) { s->types[i].pszName = dup_w(f[i].pszName); s->types[i].pszSpec = dup_w(f[i].pszSpec); }
    s->n_types = n;
    if (!s->type) s->type = 1;
    CHANGED(s);
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE sh_set_type(void *p, UINT i) {
    Shim *s = of(p);
    if (!s->showing) FWD(IFileDialog_SetFileTypeIndex(s->real, i));
    s->type = i;
    s->type_rev++;
    CHANGED(s);
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE sh_get_type(void *p, UINT *i) {
    Shim *s = of(p);
    if (!i) return E_POINTER;
    if (!s->showing && !s->have_result) return IFileDialog_GetFileTypeIndex(s->real, i);
    *i = s->type;
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE sh_advise(void *p, IFileDialogEvents *ev, DWORD *cookie) {
    Shim *s = of(p);
    if (!ev || !cookie) return E_POINTER;
    FWD(IFileDialog_Advise(s->real, ev, cookie));
    Sink *a = realloc(s->sinks, ((size_t)s->n_sinks + 1) * sizeof *a);
    if (!a) { s->foreign = true; return S_OK; }
    s->sinks = a;
    Sink *k = &a[s->n_sinks++];
    k->ev = ev;
    k->ctl = NULL;
    k->cookie = *cookie;
    IFileDialogEvents_AddRef(ev);
    if (FAILED(IFileDialogEvents_QueryInterface(ev, &IID_IFileDialogControlEvents, (void **)&k->ctl))) k->ctl = NULL;
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE sh_unadvise(void *p, DWORD cookie) {
    Shim *s = of(p);
    HRESULT hr = IFileDialog_Unadvise(s->real, cookie);
    for (int i = 0; i < s->n_sinks; i++) {
        if (s->sinks[i].cookie != cookie) continue;
        Sink k = s->sinks[i];
        memmove(&s->sinks[i], &s->sinks[i + 1], (size_t)(s->n_sinks - i - 1) * sizeof k);
        s->n_sinks--;
        if (k.ctl) IFileDialogControlEvents_Release(k.ctl);
        IFileDialogEvents_Release(k.ev);
        break;
    }
    return hr;
}
static HRESULT STDMETHODCALLTYPE sh_set_options(void *p, FILEOPENDIALOGOPTIONS o) {
    Shim *s = of(p);
    if (!s->showing) FWD(IFileDialog_SetOptions(s->real, o));
    s->options = o;
    s->options_known = true;
    CHANGED(s);
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE sh_get_options(void *p, FILEOPENDIALOGOPTIONS *o) {
    Shim *s = of(p);
    if (!o) return E_POINTER;
    if (!s->options_known) return IFileDialog_GetOptions(s->real, o);
    *o = s->options;
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE sh_set_default_folder(void *p, IShellItem *it) {
    Shim *s = of(p);
    FWD(IFileDialog_SetDefaultFolder(s->real, it));
    wchar_t *w = item_path(it);
    if (w) { free(s->def_folder); s->def_folder = w; }
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE sh_set_folder(void *p, IShellItem *it) {
    Shim *s = of(p);
    if (!s->showing) FWD(IFileDialog_SetFolder(s->real, it));
    wchar_t *w = item_path(it);
    if (w) { free(s->folder); s->folder = w; s->folder_rev++; CHANGED(s); }
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE sh_get_folder(void *p, IShellItem **out) {
    Shim *s = of(p);
    if (!out) return E_POINTER;
    if (!(s->showing || s->have_result) || !s->cur_folder) return IFileDialog_GetFolder(s->real, out);
    IShellItem_AddRef(s->cur_folder);
    *out = s->cur_folder;
    return S_OK;
}
static HRESULT one_picked(Shim *s, IShellItem **out) {
    *out = NULL;
    if (s->n_picked != 1) return s->n_picked ? E_UNEXPECTED : E_FAIL;
    IShellItem_AddRef(s->picked[0]);
    *out = s->picked[0];
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE sh_get_selection(void *p, IShellItem **out) {
    Shim *s = of(p);
    if (!out) return E_POINTER;
    return s->showing || s->have_result ? one_picked(s, out) : IFileDialog_GetCurrentSelection(s->real, out);
}
static HRESULT STDMETHODCALLTYPE sh_set_name(void *p, LPCWSTR t) {
    Shim *s = of(p);
    if (!s->showing) FWD(IFileDialog_SetFileName(s->real, t));
    set_w(&s->name, t);
    s->name_rev++;
    CHANGED(s);
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE sh_get_name(void *p, LPWSTR *t) {
    Shim *s = of(p);
    return s->showing || s->have_result ? co_str(s->name, t) : IFileDialog_GetFileName(s->real, t);
}
#define SETTER(fn, method, field)                                                                                     \
    static HRESULT STDMETHODCALLTYPE fn(void *p, LPCWSTR t) {                                                         \
        Shim *s = of(p);                                                                                              \
        if (!s->showing) FWD(method(s->real, t));                                                                     \
        set_w(&s->field, t);                                                                                          \
        CHANGED(s);                                                                                                   \
        return S_OK;                                                                                                  \
    }
SETTER(sh_set_title, IFileDialog_SetTitle, title)
SETTER(sh_set_ok, IFileDialog_SetOkButtonLabel, ok)
SETTER(sh_set_label, IFileDialog_SetFileNameLabel, label)
SETTER(sh_set_ext, IFileDialog_SetDefaultExtension, ext)

static HRESULT STDMETHODCALLTYPE sh_get_result(void *p, IShellItem **out) {
    Shim *s = of(p);
    if (!out) return E_POINTER;
    return s->have_result ? one_picked(s, out) : IFileDialog_GetResult(s->real, out);
}
static HRESULT STDMETHODCALLTYPE sh_add_place(void *p, IShellItem *it, FDAP where) {
    Shim *s = of(p);
    FWD(IFileDialog_AddPlace(s->real, it, where));
    wchar_t *w = item_path(it);
    void *a = w ? realloc(s->places, ((size_t)s->n_places + 1) * sizeof *s->places) : NULL;
    if (!a) { free(w); return S_OK; }
    s->places = a;
    int at = where == FDAP_TOP ? 0 : s->n_places;
    memmove(&s->places[at + 1], &s->places[at], (size_t)(s->n_places - at) * sizeof *s->places);
    s->places[at].path = w;
    s->places[at].top = where == FDAP_TOP;
    s->n_places++;
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE sh_close(void *p, HRESULT hr) {
    Shim *s = of(p);
    if (!s->showing) return IFileDialog_Close(s->real, hr);
    s->closing = true;
    s->close_hr = hr;
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE sh_set_client(void *p, REFGUID g) {
    Shim *s = of(p);
    FWD(IFileDialog_SetClientGuid(s->real, g));
    s->client = *g;
    s->has_client = true;
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE sh_clear_client(void *p) {
    Shim *s = of(p);
    s->forget = true;
    return IFileDialog_ClearClientData(s->real);
}
static HRESULT STDMETHODCALLTYPE sh_set_filter(void *p, IShellItemFilter *f) {
    Shim *s = of(p);
    HRESULT hr = IFileDialog_SetFilter(s->real, f);
    if (SUCCEEDED(hr) && f) s->foreign = true;   /* the picker does not ask the filter of the app */
    return hr;
}

/* ---- IFileOpenDialog and IFileSaveDialog --------------------------------------------------------------------------- */

static HRESULT items_array(Shim *s, IShellItemArray **out) {
    *out = NULL;
    if (!s->n_picked) return E_FAIL;
    LPITEMIDLIST *ids = calloc((size_t)s->n_picked, sizeof *ids);
    if (!ids) return E_OUTOFMEMORY;
    HRESULT hr = S_OK;
    for (int i = 0; i < s->n_picked && SUCCEEDED(hr); i++) hr = SHGetIDListFromObject((IUnknown *)s->picked[i], &ids[i]);
    if (SUCCEEDED(hr)) hr = SHCreateShellItemArrayFromIDLists((UINT)s->n_picked, (LPCITEMIDLIST *)ids, out);
    for (int i = 0; i < s->n_picked; i++) CoTaskMemFree(ids[i]);
    free(ids);
    return hr;
}
static HRESULT STDMETHODCALLTYPE so_results(void *p, IShellItemArray **out) {
    Shim *s = of(p);
    if (!out) return E_POINTER;
    return s->have_result ? items_array(s, out) : IFileOpenDialog_GetResults(s->real_open, out);
}
static HRESULT STDMETHODCALLTYPE so_selected(void *p, IShellItemArray **out) {
    Shim *s = of(p);
    if (!out) return E_POINTER;
    return s->showing || s->have_result ? items_array(s, out) : IFileOpenDialog_GetSelectedItems(s->real_open, out);
}

static HRESULT STDMETHODCALLTYPE ss_save_as(void *p, IShellItem *it) {
    Shim *s = of(p);
    FWD(IFileSaveDialog_SetSaveAsItem(s->real_save, it));
    wchar_t *w = item_path(it);
    wchar_t *slash = w ? wcsrchr(w, L'\\') : NULL;
    if (slash && slash[1]) {
        set_w(&s->name, slash + 1);
        s->name_rev++;
        slash[slash == w + 2 ? 1 : 0] = 0;   /* keep the slash of C:\ */
        set_w(&s->folder, w);
        s->folder_rev++;
        CHANGED(s);
    }
    free(w);
    return S_OK;
}
/* The properties of a saved file (Office): the picker does not have these fields, so the Windows dialog serves them. */
static HRESULT STDMETHODCALLTYPE ss_set_props(void *p, IPropertyStore *st) {
    Shim *s = of(p);
    s->foreign = true;
    return IFileSaveDialog_SetProperties(s->real_save, st);
}
static HRESULT STDMETHODCALLTYPE ss_collect(void *p, IPropertyDescriptionList *l, BOOL def) {
    Shim *s = of(p);
    s->foreign = true;
    return IFileSaveDialog_SetCollectedProperties(s->real_save, l, def);
}
static HRESULT STDMETHODCALLTYPE ss_get_props(void *p, IPropertyStore **st) {
    return IFileSaveDialog_GetProperties(of(p)->real_save, st);
}
static HRESULT STDMETHODCALLTYPE ss_apply(void *p, IShellItem *it, IPropertyStore *st, HWND h, IFileOperationProgressSink *k) {
    return IFileSaveDialog_ApplyProperties(of(p)->real_save, it, st, h, k);
}

/* ---- IFileDialog2 -------------------------------------------------------------------------------------------------- */

static HRESULT STDMETHODCALLTYPE s2_cancel(void *p, LPCWSTR t) {
    Shim *s = of(p);
    if (!s->showing) FWD(IFileDialog2_SetCancelButtonLabel(s->real2, t));
    set_w(&s->cancel, t);
    CHANGED(s);
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE s2_root(void *p, IShellItem *it) {
    Shim *s = of(p);
    if (it) s->foreign = true;   /* a root that limits the navigation */
    return IFileDialog2_SetNavigationRoot(s->real2, it);
}

/* ---- IOleWindow (WPF asks for it in OnFileOk) --------------------------------------------------------------------- */

static HRESULT STDMETHODCALLTYPE sw_get(void *p, HWND *h) {
    Shim *s = of(p);
    if (!h) return E_POINTER;
    if (s->showing) { *h = s->owner; return s->owner ? S_OK : E_FAIL; }
    IOleWindow *w = NULL;
    HRESULT hr = IFileDialog_QueryInterface(s->real, &IID_IOleWindow, (void **)&w);
    if (FAILED(hr)) return hr;
    hr = IOleWindow_GetWindow(w, h);
    IOleWindow_Release(w);
    return hr;
}
static HRESULT STDMETHODCALLTYPE sw_help(void *p, BOOL on) { (void)p; (void)on; return E_NOTIMPL; }

/* ---- IFileDialogCustomize ------------------------------------------------------------------------------------------ */

static HRESULT ctl_add(Shim *s, CtlKind kind, DWORD id, const wchar_t *label, const wchar_t *text, bool on) {
    Ctl *a = realloc(s->ctls, ((size_t)s->n_ctls + 1) * sizeof *a);
    if (!a) { s->foreign = true; return S_OK; }
    s->ctls = a;
    Ctl *c = &a[s->n_ctls++];
    memset(c, 0, sizeof *c);
    c->kind = kind;
    c->id = id;
    c->group = kind == CTL_GROUP ? 0 : s->group;
    c->state = CDCS_ENABLEDVISIBLE;
    c->label = dup_w(label);
    c->text = dup_w(text);
    c->checked = on;
    c->selected = (DWORD)-1;
    CHANGED(s);
    return S_OK;
}

#define C_ADD(call) do { if (!s->showing) FWD(call); else if (ctl_find(s, id)) return E_INVALIDARG; } while (0)
static HRESULT STDMETHODCALLTYPE sc_opendrop(void *p, DWORD id) {
    Shim *s = of(p);
    FWD(IFileDialogCustomize_EnableOpenDropDown(s->real_custom, id));
    return ctl_add(s, CTL_OPENDROP, id, NULL, NULL, false);
}
static HRESULT STDMETHODCALLTYPE sc_menu(void *p, DWORD id, LPCWSTR l) {
    Shim *s = of(p);
    C_ADD(IFileDialogCustomize_AddMenu(s->real_custom, id, l));
    return ctl_add(s, CTL_MENU, id, l, NULL, false);
}
static HRESULT STDMETHODCALLTYPE sc_button(void *p, DWORD id, LPCWSTR l) {
    Shim *s = of(p);
    C_ADD(IFileDialogCustomize_AddPushButton(s->real_custom, id, l));
    return ctl_add(s, CTL_BUTTON, id, l, NULL, false);
}
static HRESULT STDMETHODCALLTYPE sc_combo(void *p, DWORD id) {
    Shim *s = of(p);
    C_ADD(IFileDialogCustomize_AddComboBox(s->real_custom, id));
    return ctl_add(s, CTL_COMBO, id, NULL, NULL, false);
}
static HRESULT STDMETHODCALLTYPE sc_radio(void *p, DWORD id) {
    Shim *s = of(p);
    C_ADD(IFileDialogCustomize_AddRadioButtonList(s->real_custom, id));
    return ctl_add(s, CTL_RADIO, id, NULL, NULL, false);
}
static HRESULT STDMETHODCALLTYPE sc_check(void *p, DWORD id, LPCWSTR l, BOOL on) {
    Shim *s = of(p);
    C_ADD(IFileDialogCustomize_AddCheckButton(s->real_custom, id, l, on));
    return ctl_add(s, CTL_CHECK, id, l, NULL, on != FALSE);
}
static HRESULT STDMETHODCALLTYPE sc_edit(void *p, DWORD id, LPCWSTR t) {
    Shim *s = of(p);
    C_ADD(IFileDialogCustomize_AddEditBox(s->real_custom, id, t));
    return ctl_add(s, CTL_EDIT, id, NULL, t ? t : L"", false);
}
static HRESULT STDMETHODCALLTYPE sc_separator(void *p, DWORD id) {
    Shim *s = of(p);
    if (!s->showing) FWD(IFileDialogCustomize_AddSeparator(s->real_custom, id));
    return ctl_add(s, CTL_SEPARATOR, id, NULL, NULL, false);
}
static HRESULT STDMETHODCALLTYPE sc_text(void *p, DWORD id, LPCWSTR t) {
    Shim *s = of(p);
    C_ADD(IFileDialogCustomize_AddText(s->real_custom, id, t));
    return ctl_add(s, CTL_TEXT, id, t, NULL, false);
}
/* The setters of a control. The real dialog checks the id before Show; during Show we do. */
#define C_SET(call, change) do {                                                                                      \
        Shim *s = of(p);                                                                                              \
        Ctl *c = ctl_find(s, id);                                                                                     \
        if (!s->showing) FWD(call); else if (!c) return E_INVALIDARG;                                                 \
        if (c) { change; CHANGED(s); }                                                                                \
        return S_OK;                                                                                                  \
    } while (0)
static CtlItem *item_find(Ctl *c, DWORD item) {
    for (int i = 0; c && i < c->n_items; i++) if (c->items[i].id == item) return &c->items[i];
    return NULL;
}
static HRESULT STDMETHODCALLTYPE sc_set_label(void *p, DWORD id, LPCWSTR l) {
    C_SET(IFileDialogCustomize_SetControlLabel(s->real_custom, id, l), set_w(&c->label, l));
}
static HRESULT STDMETHODCALLTYPE sc_get_state(void *p, DWORD id, CDCONTROLSTATEF *st) {
    Ctl *c = ctl_find(of(p), id);
    if (!st) return E_POINTER;
    if (!c) return E_INVALIDARG;
    *st = (CDCONTROLSTATEF)c->state;
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE sc_set_state(void *p, DWORD id, CDCONTROLSTATEF st) {
    C_SET(IFileDialogCustomize_SetControlState(s->real_custom, id, st), c->state = (DWORD)st);
}
static HRESULT STDMETHODCALLTYPE sc_get_text(void *p, DWORD id, WCHAR **t) {
    Ctl *c = ctl_find(of(p), id);
    return c && c->kind == CTL_EDIT ? co_str(c->text, t) : E_INVALIDARG;
}
static HRESULT STDMETHODCALLTYPE sc_set_text(void *p, DWORD id, LPCWSTR t) {
    C_SET(IFileDialogCustomize_SetEditBoxText(s->real_custom, id, t), set_w(&c->text, t));
}
static HRESULT STDMETHODCALLTYPE sc_get_check(void *p, DWORD id, BOOL *on) {
    Ctl *c = ctl_find(of(p), id);
    if (!on) return E_POINTER;
    if (!c || c->kind != CTL_CHECK) return E_INVALIDARG;
    *on = c->checked;
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE sc_set_check(void *p, DWORD id, BOOL on) {
    C_SET(IFileDialogCustomize_SetCheckButtonState(s->real_custom, id, on), c->checked = on != FALSE);
}
static HRESULT STDMETHODCALLTYPE sc_add_item(void *p, DWORD id, DWORD item, LPCWSTR l) {
    Shim *s = of(p);
    Ctl *c = ctl_find(s, id);
    if (!s->showing) FWD(IFileDialogCustomize_AddControlItem(s->real_custom, id, item, l));
    if (!c || item_find(c, item)) return s->showing ? E_INVALIDARG : S_OK;
    CtlItem *a = realloc(c->items, ((size_t)c->n_items + 1) * sizeof *a);
    if (!a) { s->foreign = true; return S_OK; }
    c->items = a;
    a[c->n_items++] = (CtlItem){ item, CDCS_ENABLEDVISIBLE, dup_w(l) };
    CHANGED(s);
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE sc_remove_item(void *p, DWORD id, DWORD item) {
    C_SET(IFileDialogCustomize_RemoveControlItem(s->real_custom, id, item),
          CtlItem *i = item_find(c, item);
          if (i) {
              free(i->label);
              memmove(i, i + 1, (size_t)(&c->items[c->n_items] - (i + 1)) * sizeof *i);
              c->n_items--;
              if (c->selected == item) c->selected = (DWORD)-1;
          });
}
static HRESULT STDMETHODCALLTYPE sc_remove_all(void *p, DWORD id) {
    C_SET(IFileDialogCustomize_RemoveAllControlItems(s->real_custom, id), ctl_free_items(c); c->selected = (DWORD)-1);
}
static HRESULT STDMETHODCALLTYPE sc_get_item_state(void *p, DWORD id, DWORD item, CDCONTROLSTATEF *st) {
    CtlItem *i = item_find(ctl_find(of(p), id), item);
    if (!st) return E_POINTER;
    if (!i) return E_INVALIDARG;
    *st = (CDCONTROLSTATEF)i->state;
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE sc_set_item_state(void *p, DWORD id, DWORD item, CDCONTROLSTATEF st) {
    C_SET(IFileDialogCustomize_SetControlItemState(s->real_custom, id, item, st),
          CtlItem *i = item_find(c, item); if (i) i->state = (DWORD)st);
}
static HRESULT STDMETHODCALLTYPE sc_get_selected(void *p, DWORD id, DWORD *item) {
    Ctl *c = ctl_find(of(p), id);
    if (!item) return E_POINTER;
    if (!c) return E_INVALIDARG;
    if (c->selected == (DWORD)-1) return E_FAIL;
    *item = c->selected;
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE sc_set_selected(void *p, DWORD id, DWORD item) {
    C_SET(IFileDialogCustomize_SetSelectedControlItem(s->real_custom, id, item), c->selected = item);
}
static HRESULT STDMETHODCALLTYPE sc_group(void *p, DWORD id, LPCWSTR l) {
    Shim *s = of(p);
    C_ADD(IFileDialogCustomize_StartVisualGroup(s->real_custom, id, l));
    ctl_add(s, CTL_GROUP, id, l, NULL, false);
    s->group = id;
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE sc_end_group(void *p) {
    Shim *s = of(p);
    if (!s->showing) FWD(IFileDialogCustomize_EndVisualGroup(s->real_custom));
    s->group = 0;
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE sc_prominent(void *p, DWORD id) {
    C_SET(IFileDialogCustomize_MakeProminent(s->real_custom, id), c->prominent = true);
}
static HRESULT STDMETHODCALLTYPE sc_item_text(void *p, DWORD id, DWORD item, LPCWSTR l) {
    C_SET(IFileDialogCustomize_SetControlItemText(s->real_custom, id, item, l),
          CtlItem *i = item_find(c, item); if (i) set_w(&i->label, l));
}

/* ---- the tables ---------------------------------------------------------------------------------------------------- */

/* The methods have a void pointer as their first parameter, so one function is good for each interface. A table is an
 * array of function pointers in the order of the interface (shobjidl_core.h). */
typedef void (*Fn)(void);
#define F(f) (Fn)(f)
#define DIALOG_METHODS                                                                                                \
    F(sh_qi), F(sh_addref), F(sh_release), F(sh_show), F(sh_set_types), F(sh_set_type), F(sh_get_type), F(sh_advise), \
    F(sh_unadvise), F(sh_set_options), F(sh_get_options), F(sh_set_default_folder), F(sh_set_folder),                 \
    F(sh_get_folder), F(sh_get_selection), F(sh_set_name), F(sh_get_name), F(sh_set_title), F(sh_set_ok),             \
    F(sh_set_label), F(sh_get_result), F(sh_add_place), F(sh_set_ext), F(sh_close), F(sh_set_client),                 \
    F(sh_clear_client), F(sh_set_filter)

static const Fn open_vtbl[] = { DIALOG_METHODS, F(so_results), F(so_selected) };
static const Fn save_vtbl[] = { DIALOG_METHODS, F(ss_save_as), F(ss_set_props), F(ss_collect), F(ss_get_props), F(ss_apply) };
static const Fn dialog2_vtbl[] = { DIALOG_METHODS, F(s2_cancel), F(s2_root) };
static const Fn window_vtbl[] = { F(sh_qi), F(sh_addref), F(sh_release), F(sw_get), F(sw_help) };
static const Fn custom_vtbl[] = {
    F(sh_qi), F(sh_addref), F(sh_release), F(sc_opendrop), F(sc_menu), F(sc_button), F(sc_combo), F(sc_radio), F(sc_check),
    F(sc_edit), F(sc_separator), F(sc_text), F(sc_set_label), F(sc_get_state), F(sc_set_state), F(sc_get_text), F(sc_set_text),
    F(sc_get_check), F(sc_set_check), F(sc_add_item), F(sc_remove_item), F(sc_remove_all), F(sc_get_item_state),
    F(sc_set_item_state), F(sc_get_selected), F(sc_set_selected), F(sc_group), F(sc_end_group), F(sc_prominent), F(sc_item_text),
};
_Static_assert(sizeof open_vtbl == sizeof(IFileOpenDialogVtbl), "IFileOpenDialog");
_Static_assert(sizeof save_vtbl == sizeof(IFileSaveDialogVtbl), "IFileSaveDialog");
_Static_assert(sizeof dialog2_vtbl == sizeof(IFileDialog2Vtbl), "IFileDialog2");
_Static_assert(sizeof custom_vtbl == sizeof(IFileDialogCustomizeVtbl), "IFileDialogCustomize");
_Static_assert(sizeof window_vtbl == sizeof(IOleWindowVtbl), "IOleWindow");

/* ---- the class factory --------------------------------------------------------------------------------------------- */

typedef HRESULT (STDAPICALLTYPE *GetClassFn)(REFCLSID, REFIID, void **);

/* The class factory of Windows. The path comes from HKLM, because HKCU has this DLL. */
static HRESULT real_factory(REFCLSID cls, IClassFactory **out) {
    wchar_t g[40], key[120], path[MAX_PATH] = L"", full[MAX_PATH];
    DWORD n = sizeof path;
    StringFromGUID2(cls, g, 40);
    swprintf(key, 120, L"Software\\Classes\\CLSID\\%ls\\InprocServer32", g);
    if (RegGetValueW(HKEY_LOCAL_MACHINE, key, NULL, RRF_RT_REG_SZ | RRF_RT_REG_EXPAND_SZ | RRF_NOEXPAND, NULL, path, &n) != ERROR_SUCCESS)
        wcscpy(path, L"%SystemRoot%\\System32\\comdlg32.dll");
    if (!ExpandEnvironmentStringsW(path, full, MAX_PATH)) return CLASS_E_CLASSNOTAVAILABLE;
    HMODULE m = LoadLibraryExW(full, NULL, LOAD_WITH_ALTERED_SEARCH_PATH);   /* it stays: the app uses comdlg32 too */
    GetClassFn get = m ? (GetClassFn)(void *)GetProcAddress(m, "DllGetClassObject") : NULL;
    return get ? get(cls, &IID_IClassFactory, (void **)out) : CLASS_E_CLASSNOTAVAILABLE;
}

typedef struct Factory { const IClassFactoryVtbl *vtbl; volatile LONG refs; bool save; } Factory;

static HRESULT STDMETHODCALLTYPE cf_qi(IClassFactory *p, REFIID iid, void **out) {
    if (!out) return E_POINTER;
    *out = NULL;
    if (!IsEqualIID(iid, &IID_IUnknown) && !IsEqualIID(iid, &IID_IClassFactory)) return E_NOINTERFACE;
    InterlockedIncrement(&((Factory *)p)->refs);
    *out = p;
    return S_OK;
}
static ULONG STDMETHODCALLTYPE cf_addref(IClassFactory *p) { return (ULONG)InterlockedIncrement(&((Factory *)p)->refs); }
static ULONG STDMETHODCALLTYPE cf_release(IClassFactory *p) {
    LONG n = InterlockedDecrement(&((Factory *)p)->refs);
    if (!n) { free(p); InterlockedDecrement(&g_objects); }
    return (ULONG)n;
}
static HRESULT STDMETHODCALLTYPE cf_lock(IClassFactory *p, BOOL on) {
    (void)p;
    if (on) InterlockedIncrement(&g_objects); else InterlockedDecrement(&g_objects);
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE cf_create(IClassFactory *p, IUnknown *outer, REFIID iid, void **out) {
    bool save = ((Factory *)p)->save;
    IClassFactory *rf = NULL;
    if (!out) return E_POINTER;
    *out = NULL;
    HRESULT hr = real_factory(save ? &CLSID_Save : &CLSID_Open, &rf);
    if (FAILED(hr)) return hr;
    if (outer) {   /* an aggregate: only the real object can do it */
        hr = IClassFactory_CreateInstance(rf, outer, iid, out);
        IClassFactory_Release(rf);
        return hr;
    }
    IFileDialog *real = NULL;
    hr = IClassFactory_CreateInstance(rf, NULL, &IID_IFileDialog, (void **)&real);
    IClassFactory_Release(rf);
    if (FAILED(hr)) return hr;
    Shim *s = calloc(1, sizeof *s);
    HRESULT q = s ? S_OK : E_OUTOFMEMORY;
    if (s) {
        q = save ? IFileDialog_QueryInterface(real, &IID_IFileSaveDialog, (void **)&s->real_save)
                 : IFileDialog_QueryInterface(real, &IID_IFileOpenDialog, (void **)&s->real_open);
    }
    if (FAILED(q)) {   /* no copy possible: the app gets the real dialog */
        free(s);
        hr = IFileDialog_QueryInterface(real, iid, out);
        IFileDialog_Release(real);
        return hr;
    }
    InterlockedIncrement(&g_objects);
    s->refs = 1;
    s->save = save;
    s->real = real;
    s->type = 1;
    if (FAILED(IFileDialog_QueryInterface(real, &IID_IFileDialog2, (void **)&s->real2))) s->real2 = NULL;
    if (FAILED(IFileDialog_QueryInterface(real, &IID_IFileDialogCustomize, (void **)&s->real_custom))) s->real_custom = NULL;
    s->slot[IF_MAIN].vtbl = save ? (const void *)save_vtbl : (const void *)open_vtbl;
    s->slot[IF_DIALOG2].vtbl = dialog2_vtbl;
    s->slot[IF_CUSTOM].vtbl = custom_vtbl;
    s->slot[IF_WINDOW].vtbl = window_vtbl;
    for (int i = 0; i < IF_COUNT; i++) s->slot[i].self = s;
    hr = sh_qi(&s->slot[IF_MAIN], iid, out);
    sh_release(&s->slot[IF_MAIN]);
    trace("create %s 0x%08lx", save ? "save" : "open", (unsigned long)hr);
    return hr;
}

static const IClassFactoryVtbl factory_vtbl = { cf_qi, cf_addref, cf_release, cf_create, cf_lock };

STDAPI DllGetClassObject(REFCLSID cls, REFIID iid, void **out) {
    if (!out) return E_POINTER;
    *out = NULL;
    bool save = IsEqualCLSID(cls, &CLSID_Save);
    if (!save && !IsEqualCLSID(cls, &CLSID_Open)) return CLASS_E_CLASSNOTAVAILABLE;
    Factory *f = calloc(1, sizeof *f);
    if (!f) return E_OUTOFMEMORY;
    InterlockedIncrement(&g_objects);
    f->vtbl = &factory_vtbl;
    f->refs = 1;
    f->save = save;
    HRESULT hr = cf_qi((IClassFactory *)f, iid, out);
    cf_release((IClassFactory *)f);
    return hr;
}

STDAPI DllCanUnloadNow(void) { return g_objects ? S_FALSE : S_OK; }
