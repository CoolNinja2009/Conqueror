/* adapter.cpp: 7z.dll's COM interfaces behind the C interface of src/arc/arc7.h. Only the 7-Zip headers are used
 * (no 7-Zip .cpp file is compiled in). The reference counts are written by hand. No policy here: see
 * src/arc/engine.c. It is in src/plat/win/ because 7-Zip's headers include the Windows headers. */
#ifdef _WIN32
#undef WIN32_LEAN_AND_MEAN       /* 7-Zip's headers need the COM part of windows.h */
#else
#include "Common/MyWindows.h"
#endif
#include "Common/MyInitGuid.h"   /* first: it makes the IID_ values of the headers below real definitions */

#include "7zip/Archive/IArchive.h"
#include "7zip/IPassword.h"
#include "7zip/PropID.h"

#ifdef _WIN32
#include <oleauto.h>
#else
#include "../../posix/arc7_posix.h"
#endif
#include <stdlib.h>
#include <string.h>

#include "../../../arc/arc7.h"

typedef HRESULT(WINAPI *CreateObjectFn)(const GUID *clsid, const GUID *iid, void **out);
typedef HRESULT(WINAPI *GetNumberOfFormatsFn)(UInt32 *count);
typedef HRESULT(WINAPI *GetHandlerProperty2Fn)(UInt32 index, PROPID id, PROPVARIANT *value);

static CreateObjectFn create_object;
static Arc7Format *formats;
static int format_count;

/* ---- helpers ----------------------------------------------------------------------------------------- */

static wchar_t *dup_w(const wchar_t *s) {
    if (!s) return NULL;
    size_t n = wcslen(s) + 1;
    wchar_t *d = (wchar_t *)malloc(n * sizeof *d);
    if (d) memcpy(d, s, n * sizeof *d);
    return d;
}

/* Asks the C side for a password and gives 7-Zip a BSTR (7-Zip frees it). The C buffer is cleared. */
static HRESULT ask_password(const Arc7Common *c, BSTR *out) {
    *out = NULL;
    if (!c->password) return E_ABORT;
    wchar_t buf[512];
    buf[0] = 0;
    bool given = c->password(c->user, false, buf, (int)(sizeof buf / sizeof buf[0]));
    buf[511] = 0;
    HRESULT hr = S_OK;
    if (!given) hr = E_ABORT;
    else if (!(*out = SysAllocString(buf))) hr = E_OUTOFMEMORY;
    SecureZeroMemory(buf, sizeof buf);
    return hr;
}

static HRESULT report(const Arc7Common *c, UInt64 done, UInt64 total) {
    return c->progress && !c->progress(c->user, done, total) ? E_ABORT : S_OK;
}

/* The reference count; each class writes its own QueryInterface. */
#define REFCOUNT                                                                                               \
    LONG refs_ = 1;                                                                                            \
    STDMETHOD_(ULONG, AddRef)() throw() override { return (ULONG)InterlockedIncrement(&refs_); }               \
    STDMETHOD_(ULONG, Release)() throw() override {                                                            \
        LONG n = InterlockedDecrement(&refs_);                                                                 \
        if (!n) delete this;                                                                                   \
        return (ULONG)n;                                                                                       \
    }
#define QI_BEGIN(first)                                                                                        \
    STDMETHOD(QueryInterface)(REFIID iid, void **out) throw() override {                                       \
        *out = NULL;                                                                                           \
        if (iid == IID_IUnknown) { *out = static_cast<IUnknown *>(static_cast<first *>(this)); AddRef(); return S_OK; }
#define QI_ENTRY(i) if (iid == IID_##i) { *out = static_cast<i *>(this); AddRef(); return S_OK; }
#define QI_END return E_NOINTERFACE; }

/* ---- streams ------------------------------------------------------------------------------------------ */

class InStream final : public IInStream, public IStreamGetSize {
public:
    Arc7In in;
    explicit InStream(const Arc7In &i) : in(i) {}
    ~InStream() { if (in.close) in.close(in.user); }
    REFCOUNT
    QI_BEGIN(IInStream) QI_ENTRY(ISequentialInStream) QI_ENTRY(IInStream) QI_ENTRY(IStreamGetSize) QI_END
    Z7_COM7F_IMF(Read(void *data, UInt32 size, UInt32 *processed)) override {
        UInt32 got = 0;
        bool ok = in.read(in.user, data, size, &got);
        if (processed) *processed = got;
        return ok ? S_OK : E_FAIL;
    }
    Z7_COM7F_IMF(Seek(Int64 offset, UInt32 origin, UInt64 *pos)) override {
        UInt64 p = 0;
        if (!in.seek) return E_NOTIMPL;
        bool ok = in.seek(in.user, offset, (int)origin, &p);
        if (pos) *pos = p;
        return ok ? S_OK : HRESULT_FROM_WIN32(ERROR_NEGATIVE_SEEK);
    }
    Z7_COM7F_IMF(GetSize(UInt64 *size)) override {
        if (!in.size) return E_NOTIMPL;
        *size = in.size(in.user);
        return S_OK;
    }
};

class SeqIn final : public ISequentialInStream {
public:
    Arc7In in;
    explicit SeqIn(const Arc7In &i) : in(i) {}
    ~SeqIn() { if (in.close) in.close(in.user); }
    REFCOUNT
    QI_BEGIN(ISequentialInStream) QI_ENTRY(ISequentialInStream) QI_END
    Z7_COM7F_IMF(Read(void *data, UInt32 size, UInt32 *processed)) override {
        UInt32 got = 0;
        bool ok = in.read(in.user, data, size, &got);
        if (processed) *processed = got;
        return ok ? S_OK : E_FAIL;
    }
};

/* Item data (write only) or the archive output (write, seek, set size). */
class OutStream final : public IOutStream {
public:
    Arc7Out o;
    explicit OutStream(const Arc7Out &x) : o(x) {}
    REFCOUNT
    STDMETHOD(QueryInterface)(REFIID iid, void **out) throw() override {
        *out = NULL;
        if (iid == IID_IUnknown || iid == IID_ISequentialOutStream || (iid == IID_IOutStream && o.seek)) {
            *out = static_cast<IOutStream *>(this);
            AddRef();
            return S_OK;
        }
        return E_NOINTERFACE;
    }
    Z7_COM7F_IMF(Write(const void *data, UInt32 size, UInt32 *processed)) override {
        if (processed) *processed = 0;
        if (!o.write(o.user, data, size)) return E_ABORT;   /* the engine knows why: limit, disk full, cancel */
        if (processed) *processed = size;
        return S_OK;
    }
    Z7_COM7F_IMF(Seek(Int64 offset, UInt32 origin, UInt64 *pos)) override {
        UInt64 p = 0;
        if (!o.seek) return E_NOTIMPL;
        bool ok = o.seek(o.user, offset, (int)origin, &p);
        if (pos) *pos = p;
        return ok ? S_OK : E_FAIL;
    }
    Z7_COM7F_IMF(SetSize(UInt64 size)) override {
        if (!o.set_size) return E_NOTIMPL;
        return o.set_size(o.user, size) ? S_OK : E_FAIL;
    }
};

/* ---- callbacks ------------------------------------------------------------------------------------------ */

class OpenCallback final : public IArchiveOpenCallback, public IArchiveOpenVolumeCallback,
                           public ICryptoGetTextPassword {
public:
    Arc7Common c;
    explicit OpenCallback(const Arc7Common &x) : c(x) {}
    REFCOUNT
    QI_BEGIN(IArchiveOpenCallback) QI_ENTRY(IArchiveOpenCallback) QI_ENTRY(ICryptoGetTextPassword)
        if (iid == IID_IArchiveOpenVolumeCallback && c.volume) {
            *out = static_cast<IArchiveOpenVolumeCallback *>(this);
            AddRef();
            return S_OK;
        }
    QI_END
    Z7_COM7F_IMF(SetTotal(const UInt64 *, const UInt64 *)) override { return S_OK; }
    Z7_COM7F_IMF(SetCompleted(const UInt64 *, const UInt64 *bytes)) override {
        return report(&c, bytes ? *bytes : 0, 0);
    }
    Z7_COM7F_IMF(GetProperty(PROPID id, PROPVARIANT *value)) override {
        PropVariantInit(value);
        if (id == kpidName && c.first_volume) {
            value->vt = VT_BSTR;
            value->bstrVal = SysAllocString(c.first_volume);
            return value->bstrVal ? S_OK : E_OUTOFMEMORY;
        }
        return S_OK;
    }
    Z7_COM7F_IMF(GetStream(const wchar_t *name, IInStream **stream)) override {
        *stream = NULL;
        Arc7In in;
        memset(&in, 0, sizeof in);
        if (!c.volume || !c.volume(c.user, name, &in)) return S_FALSE;   /* refused or missing */
        *stream = new InStream(in);
        return S_OK;
    }
    Z7_COM7F_IMF(CryptoGetTextPassword(BSTR *password)) override { return ask_password(&c, password); }
};

class ExtractCallback final : public IArchiveExtractCallback, public ICryptoGetTextPassword {
public:
    Arc7Extract cb;
    bool test;
    UInt32 current = 0;
    UInt64 total = 0;
    ExtractCallback(const Arc7Extract &x, bool t) : cb(x), test(t) {}
    REFCOUNT
    QI_BEGIN(IArchiveExtractCallback) QI_ENTRY(IProgress) QI_ENTRY(IArchiveExtractCallback)
        QI_ENTRY(ICryptoGetTextPassword) QI_END
    Z7_COM7F_IMF(SetTotal(UInt64 t)) override { total = t; return S_OK; }
    Z7_COM7F_IMF(SetCompleted(const UInt64 *done)) override { return report(&cb.common, done ? *done : 0, total); }
    Z7_COM7F_IMF(GetStream(UInt32 index, ISequentialOutStream **stream, Int32 mode)) override {
        *stream = NULL;
        current = index;
        if (mode == NArchive::NExtract::NAskMode::kSkip) return S_OK;
        Arc7Out sink;
        memset(&sink, 0, sizeof sink);
        bool want = cb.begin(cb.common.user, index, test, &sink);
        if (want && !test && sink.write) *stream = new OutStream(sink);
        return S_OK;
    }
    Z7_COM7F_IMF(PrepareOperation(Int32)) override { return S_OK; }
    Z7_COM7F_IMF(SetOperationResult(Int32 result)) override {
        cb.end(cb.common.user, current, (int)result);
        return S_OK;
    }
    Z7_COM7F_IMF(CryptoGetTextPassword(BSTR *password)) override { return ask_password(&cb.common, password); }
};

class UpdateCallback final : public IArchiveUpdateCallback, public ICryptoGetTextPassword2,
                             public ICryptoGetTextPassword {
public:
    Arc7Update cb;
    UInt64 total = 0;
    explicit UpdateCallback(const Arc7Update &x) : cb(x) {}
    REFCOUNT
    QI_BEGIN(IArchiveUpdateCallback) QI_ENTRY(IProgress) QI_ENTRY(IArchiveUpdateCallback)
        QI_ENTRY(ICryptoGetTextPassword2) QI_ENTRY(ICryptoGetTextPassword) QI_END
    Z7_COM7F_IMF(SetTotal(UInt64 t)) override { total = t; return S_OK; }
    Z7_COM7F_IMF(SetCompleted(const UInt64 *done)) override { return report(&cb.common, done ? *done : 0, total); }
    Z7_COM7F_IMF(GetUpdateItemInfo(UInt32 index, Int32 *new_data, Int32 *new_props, UInt32 *old)) override {
        Arc7UpdateItem it;
        memset(&it, 0, sizeof it);
        it.old_index = -1;
        cb.item(cb.common.user, index, &it);
        if (new_data) *new_data = it.new_data;
        if (new_props) *new_props = it.new_props;
        if (old) *old = it.old_index >= 0 ? (UInt32)it.old_index : (UInt32)(Int32)-1;
        return S_OK;
    }
    Z7_COM7F_IMF(GetProperty(UInt32 index, PROPID id, PROPVARIANT *value)) override {
        PropVariantInit(value);
        Arc7UpdateItem it;
        memset(&it, 0, sizeof it);
        it.old_index = -1;
        cb.item(cb.common.user, index, &it);
        switch (id) {
        case kpidPath:
            value->vt = VT_BSTR;
            value->bstrVal = SysAllocString(it.path ? it.path : L"");
            return value->bstrVal ? S_OK : E_OUTOFMEMORY;
        case kpidIsDir: value->vt = VT_BOOL; value->boolVal = it.is_dir ? VARIANT_TRUE : VARIANT_FALSE; break;
        case kpidSize: value->vt = VT_UI8; value->uhVal.QuadPart = it.size; break;
        case kpidAttrib: value->vt = VT_UI4; value->ulVal = it.attrib; break;
        case kpidPosixAttrib:         /* tar; 0x8000: the high half has the Unix mode */
            if (it.attrib & 0x8000) { value->vt = VT_UI4; value->ulVal = it.attrib >> 16; }
            break;
        case kpidSymLink:
            if (it.link_target) {
                value->vt = VT_BSTR;
                value->bstrVal = SysAllocString(it.link_target);
                return value->bstrVal ? S_OK : E_OUTOFMEMORY;
            }
            break;
        case kpidIsAnti: value->vt = VT_BOOL; value->boolVal = VARIANT_FALSE; break;
        case kpidMTime:
        case kpidCTime:
        case kpidATime: {
            uint64_t t = id == kpidMTime ? it.mtime : id == kpidCTime ? it.ctime : it.atime;
            if (t) {
                value->vt = VT_FILETIME;
                value->filetime.dwLowDateTime = (DWORD)t;
                value->filetime.dwHighDateTime = (DWORD)(t >> 32);
            }
            break;
        }
        default: break;
        }
        return S_OK;
    }
    Z7_COM7F_IMF(GetStream(UInt32 index, ISequentialInStream **stream)) override {
        *stream = NULL;
        Arc7In in;
        memset(&in, 0, sizeof in);
        if (!cb.open_source(cb.common.user, index, &in)) return E_ABORT;   /* the engine stops the job */
        *stream = new SeqIn(in);
        return S_OK;
    }
    Z7_COM7F_IMF(SetOperationResult(Int32 result)) override {
        if (cb.result) cb.result(cb.common.user, (int)result);
        return S_OK;
    }
    Z7_COM7F_IMF(CryptoGetTextPassword2(Int32 *defined, BSTR *password)) override {
        *password = NULL;
        *defined = 0;
        if (!cb.new_password) return S_OK;
        wchar_t buf[512];
        buf[0] = 0;
        bool given = cb.new_password(cb.common.user, buf, 512);
        buf[511] = 0;
        HRESULT hr = S_OK;
        if (given && buf[0]) {
            *defined = 1;
            if (!(*password = SysAllocString(buf))) hr = E_OUTOFMEMORY;
        }
        SecureZeroMemory(buf, sizeof buf);
        return hr;
    }
    Z7_COM7F_IMF(CryptoGetTextPassword(BSTR *password)) override { return ask_password(&cb.common, password); }
};

/* ---- the format table ---------------------------------------------------------------------------------- */

extern "C" bool arc7_load(const wchar_t *dll_path) {
    if (create_object) return true;
    HMODULE m = LoadLibraryExW(dll_path, NULL, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!m) return false;
    CreateObjectFn create = (CreateObjectFn)(void *)GetProcAddress(m, "CreateObject");
    GetNumberOfFormatsFn count_fn = (GetNumberOfFormatsFn)(void *)GetProcAddress(m, "GetNumberOfFormats");
    GetHandlerProperty2Fn prop = (GetHandlerProperty2Fn)(void *)GetProcAddress(m, "GetHandlerProperty2");
    UInt32 n = 0;
    if (!create || !count_fn || !prop || count_fn(&n) != S_OK || !n) { FreeLibrary(m); return false; }
    Arc7Format *f = (Arc7Format *)calloc(n, sizeof *f);
    if (!f) { FreeLibrary(m); return false; }
    for (UInt32 i = 0; i < n; i++) {
        PROPVARIANT v;
        PropVariantInit(&v);
        if (prop(i, NArchive::NHandlerPropID::kName, &v) == S_OK && v.vt == VT_BSTR)
            wcsncpy_s(f[i].name, 32, v.bstrVal, _TRUNCATE);
        PropVariantClear(&v);
        if (prop(i, NArchive::NHandlerPropID::kExtension, &v) == S_OK && v.vt == VT_BSTR)
            wcsncpy_s(f[i].ext, 64, v.bstrVal, _TRUNCATE);
        PropVariantClear(&v);
        if (prop(i, NArchive::NHandlerPropID::kClassID, &v) == S_OK && v.vt == VT_BSTR &&
            SysStringByteLen(v.bstrVal) == 16)
            memcpy(f[i].clsid, v.bstrVal, 16);
        PropVariantClear(&v);
        if (prop(i, NArchive::NHandlerPropID::kUpdate, &v) == S_OK && v.vt == VT_BOOL)
            f[i].update = v.boolVal != VARIANT_FALSE;
        PropVariantClear(&v);
        if (prop(i, NArchive::NHandlerPropID::kSignature, &v) == S_OK && v.vt == VT_BSTR) {
            UINT len = SysStringByteLen(v.bstrVal);
            if (len <= 16) { memcpy(f[i].sig, v.bstrVal, len); f[i].sig_len = (int)len; }
        }
        PropVariantClear(&v);
        if (prop(i, NArchive::NHandlerPropID::kSignatureOffset, &v) == S_OK && v.vt == VT_UI4)
            f[i].sig_offset = v.ulVal;
        PropVariantClear(&v);
    }
    formats = f;
    format_count = (int)n;
    create_object = create;
    return true;
}

extern "C" int arc7_format_count(void) { return format_count; }
extern "C" const Arc7Format *arc7_format(int i) { return i >= 0 && i < format_count ? &formats[i] : NULL; }
extern "C" int arc7_format_by_name(const wchar_t *name) {
    for (int i = 0; i < format_count; i++)
        if (!_wcsicmp(formats[i].name, name)) return i;
    return -1;
}

/* ---- archives -------------------------------------------------------------------------------------------- */

struct Arc7 {
    IInArchive *arc;
    int format;
};

static HRESULT make(int format, const GUID &iid, void **out) {
    *out = NULL;
    if (!create_object || format < 0 || format >= format_count) return E_FAIL;
    GUID clsid;
    memcpy(&clsid, formats[format].clsid, 16);
    return create_object(&clsid, &iid, out);
}

extern "C" int arc7_open(const Arc7In *in, int format, const Arc7Common *cb, Arc7 **out) {
    *out = NULL;
    InStream *stream = new InStream(*in);
    IInArchive *arc = NULL;
    HRESULT hr = make(format, IID_IInArchive, (void **)&arc);
    if (hr != S_OK || !arc) { stream->Release(); return hr != S_OK ? hr : E_FAIL; }
    OpenCallback *ocb = new OpenCallback(*cb);
    UInt64 max_start = 0;
    hr = arc->Open(stream, &max_start, ocb);
    ocb->Release();
    stream->Release();   /* the handler keeps its own reference while it is open */
    if (hr != S_OK) {
        arc->Close();
        arc->Release();
        return hr == S_FALSE ? ARC7_FALSE : hr;
    }
    Arc7 *a = (Arc7 *)calloc(1, sizeof *a);
    if (!a) { arc->Close(); arc->Release(); return E_OUTOFMEMORY; }
    a->arc = arc;
    a->format = format;
    *out = a;
    return ARC7_OK;
}

extern "C" int arc7_open_inner(Arc7 *outer, uint32_t index, int format, const Arc7Common *cb, Arc7 **out) {
    *out = NULL;
    IInArchiveGetStream *gs = NULL;
    if (outer->arc->QueryInterface(IID_IInArchiveGetStream, (void **)&gs) != S_OK || !gs) return E_NOTIMPL;
    ISequentialInStream *seq = NULL;
    HRESULT hr = gs->GetStream(index, &seq);
    gs->Release();
    if (hr != S_OK || !seq) return hr != S_OK ? hr : E_FAIL;
    IInArchive *arc = NULL;
    hr = make(format, IID_IInArchive, (void **)&arc);
    if (hr != S_OK || !arc) { seq->Release(); return hr != S_OK ? hr : E_FAIL; }
    IArchiveOpenSeq *os = NULL;
    hr = arc->QueryInterface(IID_IArchiveOpenSeq, (void **)&os);
    if (hr == S_OK && os) {
        hr = os->OpenSeq(seq);
        os->Release();
    }
    seq->Release();
    (void)cb;
    if (hr != S_OK) { arc->Close(); arc->Release(); return hr == S_FALSE ? ARC7_FALSE : hr; }
    Arc7 *a = (Arc7 *)calloc(1, sizeof *a);
    if (!a) { arc->Close(); arc->Release(); return E_OUTOFMEMORY; }
    a->arc = arc;
    a->format = format;
    *out = a;
    return ARC7_OK;
}

extern "C" void arc7_close(Arc7 *a) {
    if (!a) return;
    if (a->arc) { a->arc->Close(); a->arc->Release(); }
    free(a);
}

extern "C" int arc7_format_of(const Arc7 *a) { return a ? a->format : -1; }

extern "C" uint32_t arc7_count(Arc7 *a) {
    UInt32 n = 0;
    return a && a->arc->GetNumberOfItems(&n) == S_OK ? n : 0;
}

static bool prop_bool(IInArchive *arc, UInt32 i, PROPID id) {
    PROPVARIANT v;
    PropVariantInit(&v);
    bool r = arc->GetProperty(i, id, &v) == S_OK && v.vt == VT_BOOL && v.boolVal != VARIANT_FALSE;
    PropVariantClear(&v);
    return r;
}

static bool prop_u64(IInArchive *arc, UInt32 i, PROPID id, UInt64 *out) {
    PROPVARIANT v;
    PropVariantInit(&v);
    bool ok = arc->GetProperty(i, id, &v) == S_OK;
    bool r = true;
    if (!ok) r = false;
    else if (v.vt == VT_UI8) *out = v.uhVal.QuadPart;
    else if (v.vt == VT_UI4) *out = v.ulVal;
    else if (v.vt == VT_UI2) *out = v.uiVal;
    else if (v.vt == VT_I8) *out = (UInt64)v.hVal.QuadPart;
    else r = false;
    PropVariantClear(&v);
    return r;
}

static bool prop_filetime(IInArchive *arc, UInt32 i, PROPID id, uint64_t *out) {
    PROPVARIANT v;
    PropVariantInit(&v);
    bool r = false;
    if (arc->GetProperty(i, id, &v) == S_OK && v.vt == VT_FILETIME) {
        *out = ((uint64_t)v.filetime.dwHighDateTime << 32) | v.filetime.dwLowDateTime;
        r = true;
    }
    PropVariantClear(&v);
    return r;
}

extern "C" bool arc7_item(Arc7 *a, uint32_t i, Arc7Item *it) {
    memset(it, 0, sizeof *it);
    if (!a) return false;
    IInArchive *arc = a->arc;
    PROPVARIANT v;
    PropVariantInit(&v);
    if (arc->GetProperty(i, kpidPath, &v) == S_OK && v.vt == VT_BSTR) it->path = dup_w(v.bstrVal);
    PropVariantClear(&v);
    if (arc->GetProperty(i, kpidComment, &v) == S_OK && v.vt == VT_BSTR && v.bstrVal && v.bstrVal[0])
        it->comment = dup_w(v.bstrVal);
    PropVariantClear(&v);
    if (arc->GetProperty(i, kpidMethod, &v) == S_OK && v.vt == VT_BSTR && v.bstrVal)
        wcsncpy_s(it->method, 32, v.bstrVal, _TRUNCATE);
    PropVariantClear(&v);
    if (arc->GetProperty(i, kpidHostOS, &v) == S_OK && v.vt == VT_BSTR && v.bstrVal)
        wcsncpy_s(it->host_os, 32, v.bstrVal, _TRUNCATE);
    PropVariantClear(&v);
    it->is_dir = prop_bool(arc, i, kpidIsDir);
    it->encrypted = prop_bool(arc, i, kpidEncrypted);
    it->alt_stream = prop_bool(arc, i, kpidIsAltStream);
    it->anti = prop_bool(arc, i, kpidIsAnti);
    UInt64 u = 0;
    if (prop_u64(arc, i, kpidSize, &u)) { it->size = u; it->has_size = true; }
    if (prop_u64(arc, i, kpidPackSize, &u)) it->pack_size = u;
    if (prop_u64(arc, i, kpidBlock, &u)) { it->block = u; it->has_block = true; }
    if (prop_u64(arc, i, kpidCRC, &u)) { it->crc = (uint32_t)u; it->has_crc = true; }
    if (prop_u64(arc, i, kpidAttrib, &u)) { it->attrib = (uint32_t)u; it->has_attrib = true; }
    if (prop_u64(arc, i, kpidPosixAttrib, &u)) { it->posix_mode = (uint32_t)u; it->has_posix = true; }
    if (prop_filetime(arc, i, kpidMTime, &it->mtime)) it->has_mtime = true;
    if (prop_filetime(arc, i, kpidCTime, &it->ctime)) it->has_ctime = true;
    if (prop_filetime(arc, i, kpidATime, &it->atime)) it->has_atime = true;
    /* A link entry: a link target of either kind. */
    static const PROPID link_ids[2] = { kpidSymLink, kpidHardLink };
    for (int k = 0; k < 2; k++) {
        if (arc->GetProperty(i, link_ids[k], &v) == S_OK && v.vt == VT_BSTR && v.bstrVal && v.bstrVal[0]) {
            it->link = true;
            it->hard_link = k == 1;
            if (!it->link_target) it->link_target = dup_w(v.bstrVal);
        }
        PropVariantClear(&v);
    }
    return true;
}

extern "C" void arc7_item_free(Arc7Item *it) {
    if (!it) return;
    free(it->path);
    free(it->comment);
    free(it->link_target);
    it->path = it->comment = it->link_target = NULL;
}

extern "C" void arc7_info(Arc7 *a, Arc7Info *info) {
    memset(info, 0, sizeof *info);
    if (!a) return;
    if (a->format >= 0 && a->format < format_count)
        wcsncpy_s(info->format_name, 32, formats[a->format].name, _TRUNCATE);
    PROPVARIANT v;
    PropVariantInit(&v);
    if (a->arc->GetArchiveProperty(kpidErrorFlags, &v) == S_OK && v.vt == VT_UI4) info->error_flags = v.ulVal;
    PropVariantClear(&v);
    if (a->arc->GetArchiveProperty(kpidWarningFlags, &v) == S_OK && v.vt == VT_UI4) info->warning_flags = v.ulVal;
    PropVariantClear(&v);
    if (a->arc->GetArchiveProperty(kpidError, &v) == S_OK && v.vt == VT_BSTR) info->has_error = true;
    PropVariantClear(&v);
    if (a->arc->GetArchiveProperty(kpidSolid, &v) == S_OK && v.vt == VT_BOOL) info->solid = v.boolVal != VARIANT_FALSE;
    PropVariantClear(&v);
    if (a->arc->GetArchiveProperty(kpidEncrypted, &v) == S_OK && v.vt == VT_BOOL)
        info->encrypted_headers = v.boolVal != VARIANT_FALSE;
    PropVariantClear(&v);
    if (a->arc->GetArchiveProperty(kpidIsVolume, &v) == S_OK && v.vt == VT_BOOL)
        info->is_volume = v.boolVal != VARIANT_FALSE;
    PropVariantClear(&v);
    if (a->arc->GetArchiveProperty(kpidNumVolumes, &v) == S_OK && v.vt == VT_UI4) info->volumes = v.ulVal;
    PropVariantClear(&v);
    if (a->arc->GetArchiveProperty(kpidPhySize, &v) == S_OK && v.vt == VT_UI8) info->phy_size = v.uhVal.QuadPart;
    PropVariantClear(&v);
    if (a->arc->GetArchiveProperty(kpidHeadersSize, &v) == S_OK && v.vt == VT_UI8) info->headers_size = v.uhVal.QuadPart;
    PropVariantClear(&v);
    if (a->arc->GetArchiveProperty(kpidOffset, &v) == S_OK && v.vt == VT_UI8) info->offset = v.uhVal.QuadPart;
    PropVariantClear(&v);
    if (a->arc->GetArchiveProperty(kpidMethod, &v) == S_OK && v.vt == VT_BSTR && v.bstrVal)
        wcsncpy_s(info->method, 96, v.bstrVal, _TRUNCATE);
    PropVariantClear(&v);
    if (a->arc->GetArchiveProperty(kpidComment, &v) == S_OK && v.vt == VT_BSTR && v.bstrVal && v.bstrVal[0])
        info->comment = dup_w(v.bstrVal);
    PropVariantClear(&v);
}

extern "C" void arc7_info_free(Arc7Info *info) {
    if (!info) return;
    free(info->comment);
    info->comment = NULL;
}

extern "C" int arc7_extract(Arc7 *a, const uint32_t *indices, uint32_t count, bool test, const Arc7Extract *cb) {
    if (!a) return E_FAIL;
    ExtractCallback *ecb = new ExtractCallback(*cb, test);
    HRESULT hr = a->arc->Extract(indices, indices ? count : (UInt32)(Int32)-1, test ? 1 : 0, ecb);
    ecb->Release();
    return hr;
}

static HRESULT set_props(IUnknown *obj, const Arc7Prop *props, int n) {
    if (n <= 0) return S_OK;
    ISetProperties *sp = NULL;
    if (obj->QueryInterface(IID_ISetProperties, (void **)&sp) != S_OK || !sp) return E_NOTIMPL;
    const wchar_t **names = (const wchar_t **)calloc((size_t)n, sizeof *names);
    PROPVARIANT *values = (PROPVARIANT *)calloc((size_t)n, sizeof *values);
    HRESULT hr = names && values ? S_OK : E_OUTOFMEMORY;
    for (int i = 0; hr == S_OK && i < n; i++) {
        names[i] = props[i].name;
        PropVariantInit(&values[i]);
        if (props[i].kind == 0) { values[i].vt = VT_UI4; values[i].ulVal = props[i].u; }
        else if (props[i].kind == 2) { values[i].vt = VT_BOOL; values[i].boolVal = props[i].b ? VARIANT_TRUE : VARIANT_FALSE; }
        else {
            values[i].vt = VT_BSTR;
            values[i].bstrVal = SysAllocString(props[i].s ? props[i].s : L"");
            if (!values[i].bstrVal) hr = E_OUTOFMEMORY;
        }
    }
    if (hr == S_OK) hr = sp->SetProperties(names, values, (UInt32)n);
    for (int i = 0; values && i < n; i++) PropVariantClear(&values[i]);
    free(names);
    free(values);
    sp->Release();
    return hr;
}

extern "C" int arc7_update(Arc7 *existing, int format, const Arc7Prop *props, int prop_count, const Arc7Out *out,
                           const Arc7Update *cb) {
    IOutArchive *oa = NULL;
    HRESULT hr;
    if (existing) hr = existing->arc->QueryInterface(IID_IOutArchive, (void **)&oa);
    else hr = make(format, IID_IOutArchive, (void **)&oa);
    if (hr != S_OK || !oa) return hr != S_OK ? hr : E_NOTIMPL;
    hr = set_props(oa, props, prop_count);
    if (hr == S_OK) {
        OutStream *os = new OutStream(*out);
        UpdateCallback *ucb = new UpdateCallback(*cb);
        hr = oa->UpdateItems(os, cb->count, ucb);
        ucb->Release();
        os->Release();
    }
    oa->Release();
    return hr;
}
