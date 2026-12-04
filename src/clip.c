/* clip.c: files on the Windows clipboard. See clip.h. */
#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>
#include <stdlib.h>
#include <string.h>
#include "clip.h"
#include "util.h"

static UINT effect_format(void) {
    static UINT f;
    if (!f) f = RegisterClipboardFormatW(CFSTR_PREFERREDDROPEFFECT);
    return f;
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
    HGLOBAL drop = clip_hdrop_make(paths, count);
    if (!drop) return false;
    HGLOBAL effect = GlobalAlloc(GMEM_MOVEABLE, sizeof(DWORD));
    if (effect) {
        DWORD *e = GlobalLock(effect);
        *e = cut ? DROPEFFECT_MOVE : DROPEFFECT_COPY | DROPEFFECT_LINK;
        GlobalUnlock(effect);
    }
    if (!open_clipboard(owner)) {
        GlobalFree(drop);
        if (effect) GlobalFree(effect);
        return false;
    }
    EmptyClipboard();
    bool ok = SetClipboardData(CF_HDROP, drop) != NULL;
    if (!ok) GlobalFree(drop);
    if (effect && !SetClipboardData(effect_format(), effect)) GlobalFree(effect);
    CloseClipboard();
    return ok;
}

bool clip_has_files(void) { return IsClipboardFormatAvailable(CF_HDROP) != 0; }

uint32_t clip_seq(void) { return GetClipboardSequenceNumber(); }

int clip_get_files(wchar_t ***out, bool *cut, void *owner) {
    *out = NULL;
    if (cut) *cut = false;
    if (!clip_has_files() || !open_clipboard(owner)) return 0;
    int n = clip_hdrop_read(GetClipboardData(CF_HDROP), out);
    HANDLE effect = GetClipboardData(effect_format());
    if (n && cut && effect) {
        DWORD *e = GlobalLock(effect);
        /* a move only when the source offered nothing else: Explorer's Cut is DROPEFFECT_MOVE alone */
        if (e) { *cut = (*e & DROPEFFECT_MOVE) && !(*e & DROPEFFECT_COPY); GlobalUnlock(effect); }
    }
    CloseClipboard();
    return n;
}

void clip_moved(uint32_t seq, void *owner) {
    if (clip_seq() != seq || !open_clipboard(owner)) return;
    if (clip_seq() == seq) EmptyClipboard();
    CloseClipboard();
}
