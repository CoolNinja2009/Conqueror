/* openers.c: the apps of "Always open with" on Windows (plat_openers.h). IAssocHandler gives the same list as "Open with" of
 * File Explorer, also with Store apps, and starts each app the way it is registered. */
#define COBJMACROS
#include "win.h"

#include <shlobj.h>
#include <shobjidl.h>
#include <shlwapi.h>
#include <stdio.h>
#include <stdlib.h>

#include "../plat_openers.h"
#include "../plat_shell.h"

static bool narrow(const wchar_t *w, char *out, int cap) { return WideCharToMultiByte(CP_UTF8, 0, w, -1, out, cap, NULL, NULL) > 0; }

/* Calls each for every handler until it returns true. */
static bool walk(const PlatChar *path, bool (*each)(IAssocHandler *h, const char *id, void *user), void *user) {
    const wchar_t *ext = PathFindExtensionW(path);
    IEnumAssocHandlers *e = NULL;
    if (!ext[0] || FAILED(SHAssocEnumHandlers(ext, ASSOC_FILTER_NONE, &e))) return false;
    IAssocHandler *h;
    ULONG got;
    bool hit = false;
    while (!hit && IEnumAssocHandlers_Next(e, 1, &h, &got) == S_OK && got) {
        LPWSTR name = NULL;
        char id[1024];
        if (SUCCEEDED(IAssocHandler_GetName(h, &name)) && name && narrow(name, id, sizeof id)) hit = each(h, id, user);
        CoTaskMemFree(name);
        IAssocHandler_Release(h);
    }
    IEnumAssocHandlers_Release(e);
    return hit;
}

/* The icon of a Store app is a PNG file in its package ("@{package?ms-resource:...}"). */
static void icon_of(IAssocHandler *h, char *out, int cap) {
    LPWSTR at = NULL;
    int index = 0;
    wchar_t file[1024];
    if (SUCCEEDED(IAssocHandler_GetIconLocation(h, &at, &index)) && at) {
        const wchar_t *from = at;
        if (at[0] == L'@') from = SUCCEEDED(SHLoadIndirectString(at, file, 1024, NULL)) ? file : L"";
        if (!narrow(from, out, cap)) out[0] = 0;
    }
    CoTaskMemFree(at);
}

typedef struct List { PlatOpener *v; int n, cap, front; } List;

static bool add(IAssocHandler *h, const char *id, void *user) {
    List *l = user;
    LPWSTR ui = NULL;
    PlatOpener o = { 0 };
    snprintf(o.id, sizeof o.id, "%s", id);
    bool ok = SUCCEEDED(IAssocHandler_GetUIName(h, &ui)) && ui && narrow(ui, o.name, sizeof o.name) && o.name[0];
    CoTaskMemFree(ui);
    for (int i = 0; ok && i < l->n; i++) ok = _stricmp(l->v[i].id, id) != 0;
    if (!ok) return false;
    icon_of(h, o.icon, sizeof o.icon);
    if (l->n == l->cap) {
        int cap = l->cap ? l->cap * 2 : 16;
        PlatOpener *v = realloc(l->v, (size_t)cap * sizeof *v);
        if (!v) return true;
        l->v = v;
        l->cap = cap;
    }
    int at = IAssocHandler_IsRecommended(h) == S_OK ? l->front++ : l->n;
    memmove(l->v + at + 1, l->v + at, (size_t)(l->n - at) * sizeof *l->v);
    l->v[at] = o;
    l->n++;
    return false;
}

int plat_openers(const PlatChar *path, PlatOpener **out) {
    List l = { 0 };
    walk(path, add, &l);
    *out = l.v;
    return l.n;
}

/* An app that was removed can still be in the list of Windows. */
static bool there(const char *id) {
    wchar_t exe[1024];
    return MultiByteToWideChar(CP_UTF8, 0, id, -1, exe, 1024) && (PathIsRelativeW(exe) || PathFileExistsW(exe));
}

typedef struct Start { const char *id, *name; bool by_name; IDataObject *data; bool ok; } Start;

static bool start(IAssocHandler *h, const char *id, void *user) {
    Start *s = user;
    if (s->by_name) {
        LPWSTR ui = NULL;
        char name[128];
        bool same = SUCCEEDED(IAssocHandler_GetUIName(h, &ui)) && ui && narrow(ui, name, sizeof name) && !strcmp(name, s->name);
        CoTaskMemFree(ui);
        if (!same) return false;
    } else if (_stricmp(id, s->id)) return false;
    if (!there(id)) return false;
    s->ok = SUCCEEDED(IAssocHandler_Invoke(h, s->data));
    return true;
}

bool plat_opener_open(const char *id, const char *name, const PlatChar *path) {
    wchar_t exe[1024];
    if (!MultiByteToWideChar(CP_UTF8, 0, id, -1, exe, 1024)) return false;
    bool program = !PathIsRelativeW(exe) && PathFileExistsW(exe);
    IShellItem *item = NULL;
    Start s = { .id = id, .name = name };
    if (SUCCEEDED(SHCreateItemFromParsingName(path, NULL, &IID_IShellItem, (void **)&item))) {
        if (SUCCEEDED(IShellItem_BindToHandler(item, NULL, &BHID_DataObject, &IID_IDataObject, (void **)&s.data))) {
            if (!walk(path, start, &s) && !program && name[0]) {
                s.by_name = true;
                walk(path, start, &s);
            }
            IDataObject_Release(s.data);
        }
        IShellItem_Release(item);
    }
    if (s.ok || !program) return s.ok;
    size_t cap = wcslen(path) + 3;
    wchar_t *args = malloc(cap * sizeof *args);
    if (!args) return false;
    swprintf_s(args, cap, L"\"%s\"", path);
    bool ok = plat_shell_run(exe, args, NULL);
    free(args);
    return ok;
}
