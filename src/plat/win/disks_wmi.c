/* disks_wmi.c: the storage classes of WMI, and the thread of the requests `pool` and `iscsi` (disks_wmi.h). ConquerorAdmin.exe only.
 *
 * An object of Windows becomes a JSON object, and the values of a method come from one. The type of each value is the one that the class of
 * Windows names. A value can be a password, so each copy of it goes to zero, and no error text has a value. */
#define COBJMACROS
#include "win.h"

#include <wbemidl.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../plat_sync.h"
#include "../plat_text.h"
#include "disks_wmi.h"

typedef struct Wmi { IWbemLocator *l; IWbemServices *s; } Wmi;

/* ---- values -------------------------------------------------------------------------------------------------------------- */

static BSTR bstr_of(const char *s) {
    int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s, -1, NULL, 0);
    BSTR b = n > 0 ? SysAllocStringLen(NULL, (UINT)n - 1) : NULL;
    if (b) MultiByteToWideChar(CP_UTF8, 0, s, -1, b, n);
    return b;
}
static void bstr_wipe(BSTR b) {
    if (b) SecureZeroMemory(b, SysStringByteLen(b));
    SysFreeString(b);
}

static void put_text(WdBuf *b, BSTR s, bool number, bool path) {
    if (!s) { wd_put(b, "null"); return; }
    if (path) { const wchar_t *c = wcschr(s, L':'); if (c && s[0] == L'\\') s = (BSTR)(c + 1); }      /* without the PC and the namespace */
    int n = WideCharToMultiByte(CP_UTF8, 0, s, -1, NULL, 0, NULL, NULL);
    char *t = n > 0 ? malloc((size_t)n) : NULL;
    if (!t) { b->bad = true; return; }
    WideCharToMultiByte(CP_UTF8, 0, s, -1, t, n, NULL, NULL);
    if (number && t[0] && !t[strspn(t, "0123456789")]) wd_put(b, "%s", t);
    else wd_str(b, t, 4000);
    free(t);
}
/* 64-bit numbers come as texts */
static void put_value(WdBuf *b, const VARIANT *x, CIMTYPE type) {
    CIMTYPE one = type & ~CIM_FLAG_ARRAY;
    bool number = one == CIM_UINT64 || one == CIM_SINT64;
    if (x->vt == VT_BSTR) put_text(b, x->bstrVal, number, one == CIM_REFERENCE);
    else if (x->vt == VT_BOOL) wd_put(b, x->boolVal ? "true" : "false");
    else if (x->vt == VT_I4) wd_put(b, one == CIM_SINT32 ? "%ld" : "%lu", x->lVal);
    else if (x->vt == VT_I2) wd_put(b, "%d", x->iVal);
    else if (x->vt == VT_UI1) wd_put(b, "%u", x->bVal);
    else if (x->vt == (VT_ARRAY | VT_I4) || x->vt == (VT_ARRAY | VT_BSTR)) {
        LONG lo = 0, hi = -1;
        SafeArrayGetLBound(x->parray, 1, &lo);
        SafeArrayGetUBound(x->parray, 1, &hi);
        wd_put(b, "[");
        for (LONG k = lo; k <= hi && k - lo < 64; k++) {
            VARIANT v;
            VariantInit(&v);
            v.vt = x->vt & ~VT_ARRAY;
            if (k > lo) wd_put(b, ",");
            if (FAILED(SafeArrayGetElement(x->parray, &k, &v.lVal))) wd_put(b, "null");
            else put_value(b, &v, one);
            VariantClear(&v);
        }
        wd_put(b, "]");
    } else wd_put(b, "null");
}
static void put_member(WdBuf *b, IWbemClassObject *o, const wchar_t *name, const char *key) {
    VARIANT x;
    CIMTYPE type = 0;
    VariantInit(&x);
    wd_put(b, "\"%s\":", key);
    if (FAILED(IWbemClassObject_Get(o, name, 0, &x, &type, NULL))) wd_put(b, "null");
    else put_value(b, &x, type);
    VariantClear(&x);
}
static JsonNode *tree_of(WdBuf *b) {
    JsonNode *n = !b->bad && b->s ? json_parse(b->s, b->n) : NULL;
    wd_buf_free(b);
    return n;
}

/* ---- the calls ------------------------------------------------------------------------------------------------------------ */

static HRESULT blanket(void *p) { return CoSetProxyBlanket((IUnknown *)p, RPC_C_AUTHN_WINNT, RPC_C_AUTHZ_NONE, NULL, RPC_C_AUTHN_LEVEL_PKT_PRIVACY, RPC_C_IMP_LEVEL_IMPERSONATE, NULL, EOAC_NONE); }

static JsonNode *wmi_rows(WdWmi *self, const char *cls, const char *props, uint32_t *err) {
    Wmi *w = self->self;
    IEnumWbemClassObject *all = NULL;
    WdBuf b = { 0 };
    BSTR name = bstr_of(cls);
    HRESULT r = name ? IWbemServices_CreateInstanceEnum(w->s, name, WBEM_FLAG_FORWARD_ONLY | WBEM_FLAG_RETURN_IMMEDIATELY, NULL, &all) : E_OUTOFMEMORY;
    if (SUCCEEDED(r)) blanket(all);
    wd_put(&b, "[");
    for (int n = 0; SUCCEEDED(r); n++) {
        IWbemClassObject *o = NULL;
        ULONG got = 0;
        r = IEnumWbemClassObject_Next(all, 60000, 1, &o, &got);
        if (r == WBEM_S_TIMEDOUT) r = HRESULT_FROM_WIN32(ERROR_TIMEOUT);      /* a short list would be a wrong one */
        if (r != WBEM_S_NO_ERROR || !got) break;
        wd_put(&b, "%s{", n ? "," : "");
        put_member(&b, o, L"__RELPATH", "path");
        for (const char *p = props; *p;) {
            size_t k = strcspn(p, ",");
            char key[64];
            wchar_t wide[64];
            snprintf(key, sizeof key, "%.*s", (int)k, p);
            for (size_t i = 0; i <= strlen(key); i++) wide[i] = (wchar_t)key[i];
            wd_put(&b, ",");
            put_member(&b, o, wide, key);
            p += k + (p[k] == ',');
        }
        wd_put(&b, "}");
        IWbemClassObject_Release(o);
    }
    wd_put(&b, "]");
    if (all) IEnumWbemClassObject_Release(all);
    SysFreeString(name);
    JsonNode *n = SUCCEEDED(r) ? tree_of(&b) : NULL;
    wd_buf_free(&b);
    *err = n ? 0 : FAILED(r) ? (uint32_t)r : (uint32_t)E_UNEXPECTED;
    return n;
}

/* The value v in the type that the method wants. */
static HRESULT value_of(Wmi *w, const JsonNode *v, CIMTYPE type, VARIANT *x) {
    CIMTYPE one = type & ~CIM_FLAG_ARRAY;
    if (type & CIM_FLAG_ARRAY) {
        if (one != CIM_OBJECT || v->type != JSON_ARRAY || !v->count) return WBEM_E_TYPE_MISMATCH;
        SAFEARRAY *a = SafeArrayCreateVector(VT_UNKNOWN, 0, (ULONG)v->count);
        HRESULT r = a ? S_OK : E_OUTOFMEMORY;
        LONG i = 0;
        for (const JsonNode *k = v->child; SUCCEEDED(r) && k; k = k->next, i++) {
            IWbemClassObject *o = NULL;
            BSTR path = json_str(k) ? bstr_of(json_str(k)) : NULL;
            r = path ? IWbemServices_GetObject(w->s, path, 0, NULL, &o, NULL) : WBEM_E_TYPE_MISMATCH;
            if (SUCCEEDED(r)) r = SafeArrayPutElement(a, &i, o);
            if (o) IWbemClassObject_Release(o);
            SysFreeString(path);
        }
        if (FAILED(r)) { if (a) SafeArrayDestroy(a); return r; }
        x->vt = VT_ARRAY | VT_UNKNOWN;
        x->parray = a;
        return S_OK;
    }
    if (one == CIM_STRING || one == CIM_UINT64) {
        char digits[24];
        const char *s = json_str(v);
        if (one == CIM_UINT64) {
            if (v->type != JSON_NUMBER || v->number < 0 || v->number > 9007199254740991.0) return WBEM_E_TYPE_MISMATCH;
            snprintf(digits, sizeof digits, "%llu", (unsigned long long)v->number);
            s = digits;
        }
        if (!s) return WBEM_E_TYPE_MISMATCH;
        x->bstrVal = bstr_of(s);
        x->vt = VT_BSTR;
        return x->bstrVal ? S_OK : E_OUTOFMEMORY;
    }
    if (one == CIM_BOOLEAN && (v->type == JSON_TRUE || v->type == JSON_FALSE)) {
        x->vt = VT_BOOL;
        x->boolVal = v->type == JSON_TRUE ? VARIANT_TRUE : VARIANT_FALSE;
        return S_OK;
    }
    if ((one == CIM_UINT16 || one == CIM_UINT32) && v->type == JSON_NUMBER && v->number >= 0 && v->number <= (one == CIM_UINT16 ? 65535 : 2147483647)) {
        x->vt = VT_I4;
        x->lVal = (LONG)v->number;
        return S_OK;
    }
    return WBEM_E_TYPE_MISMATCH;
}

/* The values of a method as Windows wants them. It calls nothing. The caller releases *out. */
static HRESULT fill(Wmi *w, const char *path, const char *method, const char *args, IWbemClassObject **out) {
    IWbemClassObject *cls = NULL, *shape = NULL, *in = NULL;
    char name[64];
    snprintf(name, sizeof name, "%.*s", (int)strcspn(path, ".="), path);
    BSTR kind = bstr_of(name), m = bstr_of(method);
    JsonNode *a = json_parse(args, strlen(args));
    HRESULT r = kind && m && a ? IWbemServices_GetObject(w->s, kind, 0, NULL, &cls, NULL) : E_OUTOFMEMORY;
    if (SUCCEEDED(r)) r = IWbemClassObject_GetMethod(cls, m, 0, &shape, NULL);
    if (SUCCEEDED(r) && shape) r = IWbemClassObject_SpawnInstance(shape, 0, &in);
    for (const JsonNode *v = a ? a->child : NULL; SUCCEEDED(r) && v; v = v->next) {
        VARIANT x;
        CIMTYPE type = 0;
        BSTR key = bstr_of(v->key);
        VariantInit(&x);
        r = !key || !in ? WBEM_E_INVALID_METHOD_PARAMETERS : IWbemClassObject_Get(in, key, 0, NULL, &type, NULL);
        if (SUCCEEDED(r)) r = value_of(w, v, type, &x);
        if (SUCCEEDED(r)) r = IWbemClassObject_Put(in, key, 0, &x, 0);
        if (x.vt == VT_BSTR) { bstr_wipe(x.bstrVal); x.vt = VT_EMPTY; }
        VariantClear(&x);
        SysFreeString(key);
        if (v->type == JSON_STRING && v->string) SecureZeroMemory((void *)v->string, strlen(v->string));      /* it can be a password */
    }
    json_free(a);
    if (shape) IWbemClassObject_Release(shape);
    if (cls) IWbemClassObject_Release(cls);
    SysFreeString(kind);
    SysFreeString(m);
    *out = in;
    return r;
}
uint32_t wd_wmi_fits(WdWmi *self, const char *path, const char *method, const char *args) {
    IWbemClassObject *in = NULL;
    HRESULT r = fill(self->self, path, method, args, &in);
    if (in) IWbemClassObject_Release(in);
    return FAILED(r) ? (uint32_t)r : 0;
}

static uint32_t wmi_call(WdWmi *self, const char *path, const char *method, const char *args, JsonNode **out) {
    Wmi *w = self->self;
    IWbemClassObject *in = NULL, *back = NULL;
    BSTR place = bstr_of(path), m = bstr_of(method);
    if (out) *out = NULL;
    HRESULT r = place && m ? fill(w, path, method, args, &in) : E_OUTOFMEMORY;
    if (SUCCEEDED(r)) r = IWbemServices_ExecMethod(w->s, place, m, 0, NULL, in, &back, NULL);
    uint32_t result = (uint32_t)r;
    if (SUCCEEDED(r)) {
        VARIANT x;
        VariantInit(&x);
        result = back && SUCCEEDED(IWbemClassObject_Get(back, L"ReturnValue", 0, &x, NULL, NULL)) && x.vt == VT_I4 ? (uint32_t)x.lVal : (uint32_t)E_UNEXPECTED;
        VariantClear(&x);
    }
    if (out && back && (!result || result == 4096)) {
        static const char *const keys[] = { "VirtualDiskSizeMin", "VirtualDiskSizeMax", "VirtualDiskSizeDivisor" };
        WdBuf b = { 0 };
        for (int i = 0; i < 3; i++) {
            wchar_t wide[64];
            for (size_t k = 0; k <= strlen(keys[i]); k++) wide[k] = (wchar_t)keys[i][k];
            wd_put(&b, "%s", i ? "," : "{");
            put_member(&b, back, wide, keys[i]);
        }
        wd_put(&b, "}");
        *out = tree_of(&b);
    }
    if (back) IWbemClassObject_Release(back);
    if (in) IWbemClassObject_Release(in);
    SysFreeString(place);
    SysFreeString(m);
    return result;
}

static uint32_t wmi_service(WdWmi *self, int want) {
    (void)self;
    uint32_t r = 0;
    SERVICE_STATUS st = { 0 };
    SC_HANDLE m = OpenSCManagerW(NULL, NULL, SC_MANAGER_CONNECT);
    SC_HANDLE s = m ? OpenServiceW(m, L"MSiSCSI", SERVICE_QUERY_STATUS | (want ? SERVICE_START : 0) | (want == 2 ? SERVICE_CHANGE_CONFIG : 0)) : NULL;
    if (!want) r = s && QueryServiceStatus(s, &st) && st.dwCurrentState == SERVICE_RUNNING;
    else if (!s) r = GetLastError();
    else {
        if (want == 2 && !ChangeServiceConfigW(s, SERVICE_NO_CHANGE, SERVICE_AUTO_START, SERVICE_NO_CHANGE, NULL, NULL, NULL, NULL, NULL, NULL, NULL)) r = GetLastError();
        if (!r && !StartServiceW(s, 0, NULL)) { r = GetLastError(); if (r == ERROR_SERVICE_ALREADY_RUNNING) r = 0; }
        for (int i = 0; !r && i < 100; i++) {
            if (!QueryServiceStatus(s, &st)) r = GetLastError();
            else if (st.dwCurrentState == SERVICE_RUNNING) break;
            else if (i == 99) r = ERROR_SERVICE_REQUEST_TIMEOUT;
            else Sleep(100);
        }
    }
    if (s) CloseServiceHandle(s);
    if (m) CloseServiceHandle(m);
    return r;
}

bool wd_wmi_same(const char *a, const char *b) { return a && b && *a && !_stricmp(a, b); }
bool wd_wmi_linked(const JsonNode *links, const char *key, const JsonNode *objects) {
    for (const JsonNode *l = links->child; l; l = l->next) {
        const JsonNode *o = objects->child;
        while (o && !wd_wmi_same(json_get_str(l, key), json_get_str(o, "path"))) o = o->next;
        if (!o) return false;
    }
    return true;
}
bool wd_wmi_open(WdWmi *w, WdErr *e) {
    Wmi *k = calloc(1, sizeof *k);
    BSTR space = SysAllocString(L"ROOT\\Microsoft\\Windows\\Storage");
    *w = (WdWmi){ .self = k, .rows = wmi_rows, .call = wmi_call, .service = wmi_service };
    HRESULT r = k && space ? CoCreateInstance(&CLSID_WbemLocator, NULL, CLSCTX_INPROC_SERVER, &IID_IWbemLocator, (void **)&k->l) : E_OUTOFMEMORY;
    if (SUCCEEDED(r)) r = IWbemLocator_ConnectServer(k->l, space, NULL, NULL, NULL, 0, NULL, NULL, &k->s);
    if (SUCCEEDED(r)) r = blanket(k->s);
    SysFreeString(space);
    if (SUCCEEDED(r)) return true;
    wd_wmi_close(w);
    return wd_fail(e, "unsupported", "Windows doesn't show its storage classes (0x%08lx).", r);
}
void wd_wmi_close(WdWmi *w) {
    Wmi *k = w->self;
    if (k && k->s) IWbemServices_Release(k->s);
    if (k && k->l) IWbemLocator_Release(k->l);
    free(k);
    memset(w, 0, sizeof *w);
}

/* ---- the thread of a request ------------------------------------------------------------------------------------------------ */

static struct {
    void (*emit)(WdBuf *);
    bool (*forget)(int);
    PlatThread *thread;
    volatile LONG id, writes;
} C;

typedef struct Job { int id; bool net, changes; WdPool pool; WdNet n; } Job;

static bool run(Job *j, WdBuf *out, WdErr *e) {
    uint32_t err = 0;
    WdWmi w;
    if (wd_fixture()) return wd_fail(e, "unsupported", "The test disks have no storage classes.");
    if (!wd_wmi_open(&w, e)) return false;
    HANDLE lock = j->changes ? wd_job_lock(e) : NULL;                 /* no other job of a disk works now */
    bool ok = lock != INVALID_HANDLE_VALUE;
    DiskList *l = ok ? wd_list(&err) : NULL;
    if (ok && !l) ok = wd_fail(e, "engine", "The disks can't be read (Win32 error %u).", err);
    if (ok) ok = j->net ? wd_net_work(&w, l, &j->n, out, e) : wd_pool_work(&w, l, &j->pool, out, e);
    if (l) plat_disks_free(l);
    if (lock && lock != INVALID_HANDLE_VALUE) CloseHandle(lock);
    wd_wmi_close(&w);
    return ok;
}
static unsigned job_thread(void *arg) {
    Job *j = arg;
    WdErr e = { 0 };
    WdBuf b = { 0 };
    int id = j->id;
    bool com = plat_thread_os_begin(PLAT_APARTMENT_MULTI);
    wd_put(&b, "{\"id\":%d,\"event\":\"done\"", id);
    bool ok = run(j, &b, &e);
    wd_put(&b, "}");
    if (com) plat_thread_os_end();
    if (ok && !wd_buf_ok(&b)) ok = wd_fail(&e, "engine", "The answer is too long.");
    if (!ok) { wd_buf_free(&b); memset(&b, 0, sizeof b); wd_error_line(&b, id, &e); }
    SecureZeroMemory(j, sizeof *j);
    free(j);
    InterlockedExchange(&C.writes, 0);
    InterlockedExchange(&C.id, 0);
    if (C.forget(id)) C.emit(&b); else wd_buf_free(&b);
    return 0;
}

bool wd_wmi_is(const char *op) { return op && (!strcmp(op, "pool") || !strcmp(op, "iscsi")); }
void wd_wmi_init(void (*emit)(WdBuf *), bool (*forget)(int)) {
    memset(&C, 0, sizeof C);
    C.emit = emit;
    C.forget = forget;
}
bool wd_wmi_start(int id, const char *op, const JsonNode *args, WdErr *e) {
    if (C.id) return wd_fail(e, "busy", "Another request to Windows is in work.");
    if (C.thread) { plat_thread_join(C.thread, PLAT_FOREVER); plat_thread_free(C.thread); C.thread = NULL; }
    Job *j = calloc(1, sizeof *j);
    if (!j) return wd_fail(e, "engine", "Not enough memory.");
    j->id = id;
    j->net = !strcmp(op, "iscsi");
    bool ok = j->net ? wd_net_read(args, &j->n, e) : wd_pool_read(args, &j->pool, e);
    j->changes = j->net ? j->n.what != WD_NET_LIST : j->pool.apply;
    if (ok) {
        InterlockedExchange(&C.writes, j->changes);
        InterlockedExchange(&C.id, id);
        C.thread = plat_thread_start(job_thread, j);
        if (C.thread) return true;
        InterlockedExchange(&C.id, 0);
        InterlockedExchange(&C.writes, 0);
        ok = wd_fail(e, "engine", "Not enough memory.");
    }
    SecureZeroMemory(j, sizeof *j);
    free(j);
    return ok;
}
bool wd_wmi_stop(int id) { return C.id == id; }
bool wd_wmi_writes(void) { return C.writes != 0; }
void wd_wmi_end(void) {
    if (C.thread) { plat_thread_join(C.thread, PLAT_FOREVER); plat_thread_free(C.thread); }
    memset(&C, 0, sizeof C);
}
