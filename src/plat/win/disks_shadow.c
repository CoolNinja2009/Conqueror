/* disks_shadow.c: the read `shadow` (docs/notes/disks-read-protocol.md). ConquerorAdmin.exe only.
 *
 * It makes a shadow copy of each drive of the request, gives their paths to Conqueror, and removes them when the read stops or the session ends.
 * With them, a copy can read files that programs have open. The names of the shadow copies are in the file `shadows` of the folder of the helper
 * while they exist, so the next request removes the ones that a crash left. The helper removes no shadow copy that it did not make. */
#include "win.h"

#define COBJMACROS
#include <objbase.h>
#include <wbemidl.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../plat_file.h"
#include "../plat_safety.h"
#include "../plat_sync.h"
#include "disks_engine.h"

enum { MOST = 26, ID = 40 };

static struct {
    wchar_t file[1100];
    void (*emit)(WdBuf *);
    bool (*forget)(int);
    PlatThread *thread;
    HANDLE stop;
    int id;
} W;

typedef struct Want { int id, n; char letter[MOST]; } Want;

/* "{XXXXXXXX-XXXX-XXXX-XXXX-XXXXXXXXXXXX}": nothing else goes into a WMI path. */
bool wd_shadow_id(const wchar_t *s) {
    if (wcslen(s) != 38 || s[0] != L'{' || s[37] != L'}') return false;
    for (int i = 1; i < 37; i++) {
        bool dash = i == 9 || i == 14 || i == 19 || i == 24;
        if (dash ? s[i] != L'-' : !iswxdigit(s[i])) return false;
    }
    return true;
}
/* The drive letters of the request, each one once. 0: the request is not valid. */
int wd_shadow_letters(const JsonNode *volumes, char out[26]) {
    int n = 0;
    if (!volumes || volumes->type != JSON_ARRAY || volumes->count < 1 || volumes->count > MOST) return 0;
    for (const JsonNode *x = volumes->child; x; x = x->next) {
        const char *s = json_str(x);
        if (!s || strlen(s) != 2 || s[1] != ':' || !((s[0] | 32) >= 'a' && (s[0] | 32) <= 'z')) return 0;
        char c = (char)(s[0] & ~32);
        if (!memchr(out, c, (size_t)n)) out[n++] = c;
    }
    return n;
}

static IWbemServices *connect(void) {
    IWbemLocator *loc = NULL;
    IWbemServices *svc = NULL;
    BSTR ns = SysAllocString(L"ROOT\\CIMV2");
    if (ns && SUCCEEDED(CoCreateInstance(&CLSID_WbemLocator, NULL, CLSCTX_INPROC_SERVER, &IID_IWbemLocator, (void **)&loc)) &&
        SUCCEEDED(IWbemLocator_ConnectServer(loc, ns, NULL, NULL, NULL, WBEM_FLAG_CONNECT_USE_MAX_WAIT, NULL, NULL, &svc)) &&
        FAILED(CoSetProxyBlanket((IUnknown *)svc, RPC_C_AUTHN_WINNT, RPC_C_AUTHZ_NONE, NULL, RPC_C_AUTHN_LEVEL_PKT_PRIVACY, RPC_C_IMP_LEVEL_IMPERSONATE, NULL, EOAC_NONE))) {
        IWbemServices_Release(svc);
        svc = NULL;
    }
    if (loc) IWbemLocator_Release(loc);
    SysFreeString(ns);
    return svc;
}
static bool put_text(IWbemClassObject *o, const wchar_t *name, const wchar_t *text) {
    VARIANT v;
    VariantInit(&v);
    v.vt = VT_BSTR;
    v.bstrVal = SysAllocString(text);
    bool ok = v.bstrVal && SUCCEEDED(IWbemClassObject_Put(o, name, 0, &v, 0));
    VariantClear(&v);
    return ok;
}
static bool get_text(IWbemClassObject *o, const wchar_t *name, wchar_t *out, int cap) {
    VARIANT v;
    VariantInit(&v);
    out[0] = 0;
    if (SUCCEEDED(IWbemClassObject_Get(o, name, 0, &v, NULL, NULL)) && v.vt == VT_BSTR && (int)SysStringLen(v.bstrVal) < cap) wcscpy(out, v.bstrVal);
    VariantClear(&v);
    return out[0] != 0;
}
static void instance(wchar_t *out, const wchar_t *id) { swprintf(out, 100, L"Win32_ShadowCopy.ID=\"%ls\"", id); }

/* One shadow copy: its ID and its device. 0, a number of Win32_ShadowCopy.Create, or an HRESULT. */
static uint32_t make(IWbemServices *svc, char letter, wchar_t *id, wchar_t *device) {
    IWbemClassObject *cls = NULL, *in_def = NULL, *in = NULL, *out = NULL, *made = NULL;
    BSTR name = SysAllocString(L"Win32_ShadowCopy"), method = SysAllocString(L"Create");
    wchar_t root[4] = { (wchar_t)letter, L':', L'\\', 0 };
    uint32_t err = (uint32_t)E_FAIL;
    id[0] = 0;
    if (name && method && SUCCEEDED(IWbemServices_GetObject(svc, name, 0, NULL, &cls, NULL)) && SUCCEEDED(IWbemClassObject_GetMethod(cls, method, 0, &in_def, NULL)) &&
        SUCCEEDED(IWbemClassObject_SpawnInstance(in_def, 0, &in)) && put_text(in, L"Volume", root) && put_text(in, L"Context", L"ClientAccessible")) {
        HRESULT hr = IWbemServices_ExecMethod(svc, name, method, 0, NULL, in, &out, NULL);
        VARIANT v;
        VariantInit(&v);
        err = (uint32_t)hr;
        if (SUCCEEDED(hr) && SUCCEEDED(IWbemClassObject_Get(out, L"ReturnValue", 0, &v, NULL, NULL)) && (v.vt == VT_I4 || v.vt == VT_UI4)) err = v.ulVal;
        VariantClear(&v);
        if (!err && (!get_text(out, L"ShadowID", id, ID) || !wd_shadow_id(id))) { id[0] = 0; err = (uint32_t)E_UNEXPECTED; }
    }
    if (!err) {
        wchar_t p[100];
        instance(p, id);
        BSTR path = SysAllocString(p);
        if (!path || FAILED(IWbemServices_GetObject(svc, path, 0, NULL, &made, NULL)) || !get_text(made, L"DeviceObject", device, 200)) err = (uint32_t)E_UNEXPECTED;
        SysFreeString(path);
    }
    if (made) IWbemClassObject_Release(made);
    if (out) IWbemClassObject_Release(out);
    if (in) IWbemClassObject_Release(in);
    if (in_def) IWbemClassObject_Release(in_def);
    if (cls) IWbemClassObject_Release(cls);
    SysFreeString(name);
    SysFreeString(method);
    return err;
}
static bool drop(IWbemServices *svc, const wchar_t *id) {      /* true: it is gone */
    wchar_t p[100];
    instance(p, id);
    BSTR path = SysAllocString(p);
    HRESULT hr = path ? IWbemServices_DeleteInstance(svc, path, 0, NULL, NULL) : E_OUTOFMEMORY;
    SysFreeString(path);
    return SUCCEEDED(hr) || hr == WBEM_E_NOT_FOUND;
}

/* ---- the file with the names --------------------------------------------------------------------------------------------- */

static bool names_write(wchar_t id[][ID], int n) {
    if (!W.file[0]) return false;
    if (!n) return DeleteFileW(W.file) || GetLastError() == ERROR_FILE_NOT_FOUND;
    HANDLE h = CreateFileW(W.file, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_WRITE_THROUGH, NULL);
    if (h == INVALID_HANDLE_VALUE) return false;
    bool ok = true;
    for (int i = 0; i < n; i++) {
        char s[ID + 2];
        DWORD done;
        int k = snprintf(s, sizeof s, "%ls\n", id[i]);
        ok = ok && WriteFile(h, s, (DWORD)k, &done, NULL) && done == (DWORD)k;
    }
    CloseHandle(h);
    return ok;
}
static int names_read(wchar_t id[][ID]) {
    char b[MOST * 40 + 1];
    DWORD got = 0;
    int n = 0;
    HANDLE h = W.file[0] ? CreateFileW(W.file, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, NULL) : INVALID_HANDLE_VALUE;
    if (h == INVALID_HANDLE_VALUE) return 0;
    if (!ReadFile(h, b, sizeof b - 1, &got, NULL)) got = 0;
    CloseHandle(h);
    b[got] = 0;
    for (char *s = b, *e; n < MOST && (e = strchr(s, '\n')) != NULL; s = e + 1) {
        *e = 0;
        if (strlen(s) != 38) continue;
        swprintf(id[n], ID, L"%hs", s);
        if (wd_shadow_id(id[n])) n++;
    }
    return n;
}

/* ---- the read ------------------------------------------------------------------------------------------------------------- */

static unsigned work(void *arg) {
    Want *w = arg;
    WdErr e = { 0 };
    static wchar_t id[MOST][ID];
    int n = 0;
    bool com = plat_thread_os_begin(PLAT_APARTMENT_MULTI);
    IWbemServices *svc = connect();
    if (!svc) wd_fail(&e, "engine", "The Windows service for shadow copies doesn't answer.");
    else {
        int old = names_read(id), kept = 0;
        for (int i = 0; i < old; i++) if (!drop(svc, id[i])) { if (kept != i) wcscpy(id[kept], id[i]); kept++; }
        n = kept;      /* what can't go now stays in the file */
        int first = n;
        for (int i = 0; i < w->n && !e.code && n < MOST && WaitForSingleObject(W.stop, 0) == WAIT_TIMEOUT; i++) {
            wchar_t dev[200];
            uint32_t err = make(svc, w->letter[i], id[n], dev);
            if (id[n][0]) { n++; names_write(id, n); }
            if (err) { wd_fail(&e, "unsupported", "Windows can't make a shadow copy of %c: (error %lu).", w->letter[i], (unsigned long)err); break; }
            WdBuf b = { 0 };
            char u[600], v[4] = { w->letter[i], ':', 0 };
            WideCharToMultiByte(CP_UTF8, 0, dev, -1, u, sizeof u, NULL, NULL);
            wd_put(&b, "{\"event\":\"row\",\"id\":%d,\"volume\":", w->id);
            wd_str(&b, v, 4);
            wd_put(&b, ",\"path\":");
            wd_str(&b, u, 500);
            wd_put(&b, "}");
            W.emit(&b);
        }
        if (!e.code) WaitForSingleObject(W.stop, INFINITE);
        kept = first;
        for (int i = first; i < n; i++) if (!drop(svc, id[i])) { if (kept != i) wcscpy(id[kept], id[i]); kept++; }
        names_write(id, kept);
        IWbemServices_Release(svc);
    }
    if (com) plat_thread_os_end();
    if (W.forget(w->id)) {
        WdBuf b = { 0 };
        if (e.code) wd_error_line(&b, w->id, &e); else wd_put(&b, "{\"event\":\"stopped\",\"id\":%d}", w->id);
        W.emit(&b);
    }
    free(w);
    return 0;
}

void wd_shadow_init(const wchar_t *dir, void (*emit)(WdBuf *), bool (*forget)(int)) {
    memset(&W, 0, sizeof W);
    if (dir && dir[0] && wcslen(dir) < 1000) swprintf(W.file, 1100, L"%ls\\shadows", dir);
    W.emit = emit;
    W.forget = forget;
}
bool wd_shadow_stop(int id) {
    if (!W.thread || W.id != id) return false;
    SetEvent(W.stop);
    return true;
}
void wd_shadow_end(void) {
    if (!W.thread) return;
    SetEvent(W.stop);
    plat_thread_join(W.thread, PLAT_FOREVER);
    plat_thread_free(W.thread);
    CloseHandle(W.stop);
    W.thread = NULL;
    W.stop = NULL;
}
bool wd_shadow_start(int id, const JsonNode *args, WdErr *e) {
    Want *w = calloc(1, sizeof *w);
    if (!w) return wd_fail(e, "engine", "Not enough memory.");
    w->id = id;
    w->n = wd_shadow_letters(json_get(args, "volumes"), w->letter);
    if (!w->n) { free(w); return wd_fail(e, "protocol", "The drives of the request aren't valid."); }
    if (!plat_is_elevated()) { free(w); return wd_fail(e, "denied", "A shadow copy needs administrator rights."); }
    if (W.thread) {
        if (!plat_thread_join(W.thread, 0)) { free(w); return wd_fail(e, "busy", "Another copy uses shadow copies."); }
        wd_shadow_end();
    }
    W.id = id;
    W.stop = CreateEventW(NULL, TRUE, FALSE, NULL);
    W.thread = W.stop ? plat_thread_start(work, w) : NULL;
    if (W.thread) return true;
    if (W.stop) CloseHandle(W.stop);
    W.stop = NULL;
    free(w);
    return wd_fail(e, "engine", "The work didn't start.");
}
