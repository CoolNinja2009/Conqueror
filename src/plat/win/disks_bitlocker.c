/* disks_bitlocker.c: BitLocker of one drive, for the request `care` with "do":"bitlocker" (docs/notes/disks-read-protocol.md). ConquerorAdmin.exe only.
 *
 * The steps call the methods of Win32_EncryptableVolume through WdBlVol, so a test can put a made-up drive in its place. The order keeps the files
 * safe: a drive gets a recovery key first ("prepare"), the user saves it, and "encrypt" starts only when that key is still on the drive. The
 * password and the keys go only through the pipe. No log, error or command line has them. */
#define COBJMACROS
#include "win.h"

#include <wbemidl.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "disks_engine.h"

enum { KEY_ANY = 0, KEY_TPM = 1, KEY_FILE = 2, KEY_NUMBERS = 3, KEY_PASSWORD = 8 };

/* ---- the calls ---------------------------------------------------------------------------------------------------------- */

static uint32_t call(WdBlVol *v, const wchar_t *method, WdBlArg *a, int n) { return v->call(v, method, a, n); }
static uint32_t get(WdBlVol *v, const wchar_t *method, const wchar_t *name, uint32_t *out) {
    WdBlArg a = { .name = name, .kind = WD_BL_NUMBER, .out = true };
    uint32_t r = call(v, method, &a, 1);
    *out = a.number;
    return r;
}
/* The IDs of the keys of this kind. An error is not "no key": *bad becomes its code. */
static int keys(WdBlVol *v, uint32_t kind, wchar_t id[WD_BL_KEYS][WD_BL_ID], uint32_t *bad) {
    WdBlArg a[2] = { { .name = L"KeyProtectorType", .kind = WD_BL_NUMBER, .number = kind }, { .name = L"VolumeKeyProtectorID", .kind = WD_BL_LIST, .out = true, .list = id } };
    uint32_t r = call(v, L"GetKeyProtectors", a, 2);
    if (r && r != 0x80310008) *bad = r;                      /* FVE_E_NOT_ACTIVATED: a drive without keys */
    return r ? 0 : (int)a[1].number;
}
static uint32_t drop(WdBlVol *v, const wchar_t *id) {
    WdBlArg a = { .name = L"VolumeKeyProtectorID", .kind = WD_BL_TEXT, .text = (wchar_t *)id };
    return call(v, L"DeleteKeyProtector", &a, 1);
}

static bool failed(WdErr *e, const char *what, uint32_t r) {
    const char *code = r == 0x80310027 || r == 0x80310035 ? "password"                              /* FVE_E_FAILED_AUTHENTICATION, FVE_E_INVALID_PASSWORD_FORMAT */
                     : r == 0x80310080 || r == 0x80310081 || r == 0x803100A4 ? "weak"               /* the rules of Windows for a password */
                     : r == 0x80310000 ? "locked" : r == 0x80070005 ? "denied"
                     : r == 0x8028400F || r == 0x80284008 || r == 0x80310002 || r == 0x80310015 || r == 0x80310023 || r == 0x8031003F || r == 0x80310049 || r == 0x8031005A
                       ? "unsupported"                                                              /* no TPM or it is off, no license, a drive of another Windows */
                     : r == 0x80070020 || r == 0x80070021 || r == 0x800700AA ? "in_use" : "engine";
    return wd_fail(e, code, "%s failed (0x%08x).", what, r);
}

/* ---- the recovery key --------------------------------------------------------------------------------------------------- */

/* 48 digits, in groups of six or not. Each group is a multiple of 11 below 720,896: 1 a key, 0 no key (a password), -1 a key with a wrong digit. */
int wd_bl_numbers(const char *s, char out[56]) {
    char d[49];
    int n = 0;
    out[0] = 0;
    for (; *s; s++) {
        if (*s >= '0' && *s <= '9') { if (n == 48) return 0; d[n++] = *s; }
        else if (*s != ' ' && *s != '-') return 0;
    }
    if (n != 48) return 0;
    char *o = out;
    for (int g = 0; g < 8; g++) {
        unsigned v = 0;
        for (int i = 0; i < 6; i++) { v = v * 10 + (unsigned)(d[g * 6 + i] - '0'); *o++ = d[g * 6 + i]; }
        if (v % 11 || v >= 720896) { SecureZeroMemory(d, sizeof d); SecureZeroMemory(out, 56); return -1; }
        *o++ = g < 7 ? '-' : 0;
    }
    SecureZeroMemory(d, sizeof d);
    return 1;
}

/* ---- the steps ---------------------------------------------------------------------------------------------------------- */

static bool state(WdBlVol *v, WdBl *b, WdErr *e) {
    uint32_t lock = 0, on = 0, test = 0, bad = 0;
    wchar_t id[WD_BL_KEYS][WD_BL_ID];
    uint32_t r = get(v, L"GetLockStatus", L"LockStatus", &lock);
    if (r) return failed(e, "The read of BitLocker", r);
    b->locked = lock == 1;
    b->tpm = keys(v, KEY_TPM, id, &bad) > 0 || keys(v, 4, id, &bad) > 0 || keys(v, 5, id, &bad) > 0 || keys(v, 6, id, &bad) > 0;
    b->password = keys(v, KEY_PASSWORD, id, &bad) > 0;
    b->n_keys = keys(v, KEY_NUMBERS, b->id, &bad);
    b->n_all = keys(v, KEY_ANY, id, &bad);
    SecureZeroMemory(b->key, sizeof b->key);
    b->conversion = b->percent = 0;
    b->protects = b->restart = false;
    if (b->locked) return true;                              /* its keys are only a help for the user, so an error of them does not stop the unlock */
    if (bad) return failed(e, "The read of the keys", bad);
    WdBlArg a[] = { { .name = L"PrecisionFactor", .kind = WD_BL_NUMBER, .number = 0 }, { .name = L"ConversionStatus", .kind = WD_BL_NUMBER, .out = true }, { .name = L"EncryptionPercentage", .kind = WD_BL_NUMBER, .out = true } };
    r = call(v, L"GetConversionStatus", a, 3);
    if (r) return failed(e, "The read of BitLocker", r);
    b->conversion = a[1].number;
    b->percent = a[2].number;
    if (!get(v, L"GetProtectionStatus", L"ProtectionStatus", &on)) b->protects = on == 1;
    if (v->type == 0 && !b->conversion && !get(v, L"GetHardwareTestStatus", L"TestStatus", &test)) b->restart = test == 2;
    return true;
}

static bool read_keys(WdBlVol *v, WdBl *b, WdErr *e) {
    for (int i = 0; i < b->n_keys; i++) {
        WdBlArg a[2] = { { .name = L"VolumeKeyProtectorID", .kind = WD_BL_TEXT, .text = b->id[i] }, { .name = L"NumericalPassword", .kind = WD_BL_TEXT, .out = true, .text = b->key[i], .cap = WD_BL_ID } };
        uint32_t r = call(v, L"GetKeyProtectorNumericalPassword", a, 2);
        if (r) return failed(e, "The read of the recovery key", r);
    }
    return true;
}

/* Only a drive that is not encrypted at all loses its keys: without them, an encrypted one can never be opened again. */
static bool drop_all(WdBlVol *v, const WdBl *b, WdErr *e) {
    if (b->locked || b->conversion) return wd_fail(e, "changed", "The drive is encrypted. Its keys stay.");
    uint32_t r = b->n_all ? call(v, L"DeleteKeyProtectors", NULL, 0) : 0;
    return !r || failed(e, "The remove of the keys", r);
}

static bool good_key(const wchar_t *key) {
    char text[WD_BL_ID], out[56];
    int n = WideCharToMultiByte(CP_UTF8, 0, key, -1, text, sizeof text, NULL, NULL);
    bool ok = n > 0 && wd_bl_numbers(text, out) == 1;
    SecureZeroMemory(text, sizeof text);
    SecureZeroMemory(out, sizeof out);
    return ok;
}

static bool prepare(WdBlVol *v, WdBl *b, WdErr *e) {
    wchar_t id[WD_BL_ID] = L"", key[WD_BL_ID];
    if (b->locked || b->conversion || b->restart) return wd_fail(e, "changed", "BitLocker is on for this drive already, or it waits for a restart.");
    if (!drop_all(v, b, e)) return false;                    /* of a start that the user left */
    WdBlArg a[] = { { .name = L"VolumeKeyProtectorID", .kind = WD_BL_TEXT, .out = true, .text = id, .cap = WD_BL_ID } };
    uint32_t r = call(v, L"ProtectKeyWithNumericalPassword", a, 1);      /* Windows makes the numbers */
    if (r) return failed(e, "A new recovery key", r);
    b->n_keys = 1;
    wcscpy(b->id[0], id);
    bool ok = read_keys(v, b, e);
    if (ok && !good_key(b->key[0])) ok = wd_fail(e, "engine", "Windows gave no recovery key.");
    if (!ok) { drop(v, id); return false; }
    /* The drive must have this key and no other: the user can save only what is on the screen. The key goes with its own ID. */
    wcscpy(key, b->key[0]);
    ok = state(v, b, e);
    if (ok && (b->n_keys != 1 || _wcsicmp(b->id[0], id))) ok = wd_fail(e, "changed", "Another program changed the keys of the drive.");
    if (ok) wcscpy(b->key[0], key);
    SecureZeroMemory(key, sizeof key);
    return ok;
}

/* Did the start of BitLocker work, although its call gave an error? 1: yes, 0: no, -1: Windows does not tell. */
static int began(WdBlVol *v) {
    uint32_t test = 0;
    WdBlArg a[] = { { .name = L"PrecisionFactor", .kind = WD_BL_NUMBER, .number = 0 }, { .name = L"ConversionStatus", .kind = WD_BL_NUMBER, .out = true }, { .name = L"EncryptionPercentage", .kind = WD_BL_NUMBER, .out = true } };
    if (call(v, L"GetConversionStatus", a, 3)) return -1;
    if (a[1].number) return 1;
    if (v->type != 0) return 0;
    return get(v, L"GetHardwareTestStatus", L"TestStatus", &test) ? -1 : test == 2;
}

static bool encrypt(WdBlVol *v, WdBl *b, const wchar_t *secret, const wchar_t *id, bool full, WdErr *e) {
    wchar_t mine[WD_BL_ID] = L"";
    if (b->locked || b->conversion || b->restart) return wd_fail(e, "changed", "BitLocker is on for this drive already, or it waits for a restart.");
    /* Only the key that the user saved opens the drive, and the password that comes now. A company can add its own key (type 7). */
    if (b->n_keys != 1 || _wcsicmp(b->id[0], id)) return wd_fail(e, "changed", "The recovery key that the user saved isn't on the drive any more, or there is another one.");
    if (b->password || b->tpm) return wd_fail(e, "changed", "Another program added a key to the drive.");
    if ((v->type == 0) == (secret[0] != 0)) return wd_fail(e, "protocol", "The Windows drive uses the chip of the PC, and another drive uses a password.");
    WdBlArg a[] = { { .name = L"Passphrase", .kind = WD_BL_TEXT, .text = (wchar_t *)secret }, { .name = L"VolumeKeyProtectorID", .kind = WD_BL_TEXT, .out = true, .text = mine, .cap = WD_BL_ID } };
    uint32_t r = secret[0] ? call(v, L"ProtectKeyWithPassphrase", a, 2) : call(v, L"ProtectKeyWithTPM", a + 1, 1);
    if (r) return failed(e, secret[0] ? "The password" : "The use of the TPM", r);
    /* a removable drive gets the method that older Windows can read; the others get what Windows chooses */
    WdBlArg how[] = { { .name = L"EncryptionMethod", .kind = WD_BL_NUMBER, .number = v->type == 2 ? 3u : 0u }, { .name = L"EncryptionFlags", .kind = WD_BL_NUMBER, .number = full ? 0u : 1u } };
    /* the drive of Windows: first a restart proves that the TPM opens the drive, then Windows encrypts */
    const wchar_t *method = v->type == 0 ? L"EncryptAfterHardwareTest" : L"Encrypt";
    r = call(v, method, how, 2);
    if (r == 0x80070057 && how[0].number) { how[0].number = 0; r = call(v, method, how, 2); }      /* a policy has another method */
    if (!r) return true;
    /* A lost answer is not a lost start. The key of a drive that already encrypts must stay. */
    int on = began(v);
    if (on > 0) return true;
    if (!on && mine[0]) drop(v, mine);
    return failed(e, on ? "Windows doesn't tell if BitLocker started. The start" : "The start of BitLocker", r);
}

bool wd_bl_work(WdBlVol *v, WdBl *b, WdErr *e) {
    wchar_t secret[WD_BL_SECRET] = L"", id[WD_BL_ID] = L"";
    uint32_t r = 0;
    bool ok = state(v, b, e);
    b->type = v->type;
    if (ok && b->secret[0] && !MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, b->secret, -1, secret, WD_BL_SECRET)) ok = wd_fail(e, "protocol", "The password isn't valid.");
    if (ok && b->want[0] && !MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, b->want, -1, id, WD_BL_ID)) ok = wd_fail(e, "protocol", "The key ID isn't valid.");
    if (ok) switch (b->step) {
    case WD_BL_READ: break;
    case WD_BL_KEY: ok = b->locked ? wd_fail(e, "locked", "The drive is locked.") : read_keys(v, b, e); break;
    case WD_BL_UNLOCK: {
        char digits[56];
        wchar_t w[56];
        int kind = wd_bl_numbers(b->secret, digits);
        if (!b->locked) break;
        if (kind < 0) { ok = wd_fail(e, "password", "A digit of the recovery key is wrong."); break; }
        MultiByteToWideChar(CP_UTF8, 0, digits, -1, w, 56);
        WdBlArg a = { .name = kind ? L"NumericalPassword" : L"Passphrase", .kind = WD_BL_TEXT, .text = kind ? w : secret };
        r = call(v, kind ? L"UnlockWithNumericalPassword" : L"UnlockWithPassphrase", &a, 1);
        SecureZeroMemory(digits, sizeof digits);
        SecureZeroMemory(w, sizeof w);
        if (r) {
            ok = failed(e, "The unlock", r);
            /* the drive has no password (FVE_E_PROTECTOR_NOT_FOUND), or the text can't be one: for the user, both are a wrong password */
            if (!kind && (r == 0x80310033 || !strcmp(e->code, "weak"))) e->code = "password";
        }
        break;
    }
    case WD_BL_LOCK: {
        WdBlArg a = { .name = L"ForceDismount", .kind = WD_BL_FLAG, .number = 0 };        /* never under an app that uses a file */
        if (b->locked) break;
        if (v->type == 0) { ok = wd_fail(e, "check", "The drive has the running Windows."); break; }
        if (b->conversion != 1) { ok = wd_fail(e, "changed", b->conversion ? "Windows still encrypts or decrypts the drive." : "BitLocker is off for this drive."); break; }
        if (b->n_keys < 1 && !b->password) { ok = wd_fail(e, "check", "The drive has no password and no recovery key, so nobody could unlock it here."); break; }
        r = call(v, L"Lock", &a, 1);
        if (r) ok = failed(e, "The lock", r);
        break;
    }
    case WD_BL_PREPARE: ok = prepare(v, b, e); break;
    case WD_BL_CANCEL: ok = drop_all(v, b, e); break;
    case WD_BL_ENCRYPT: ok = encrypt(v, b, secret, id, b->full, e); break;
    case WD_BL_DECRYPT:
        if (b->locked) { ok = wd_fail(e, "locked", "The drive is locked."); break; }
        r = b->conversion && b->conversion != 3 ? call(v, L"Decrypt", NULL, 0) : 0;
        if (r) ok = failed(e, "The end of BitLocker", r);
        break;
    case WD_BL_PAUSE: {                                      /* the drive of Windows: until the next start only */
        WdBlArg a = { .name = L"DisableCount", .kind = WD_BL_NUMBER, .number = 1 };
        if (b->locked) { ok = wd_fail(e, "locked", "The drive is locked."); break; }
        r = call(v, L"DisableKeyProtectors", &a, v->type == 0 ? 1 : 0);      /* the count is only for the drive of Windows */
        if (r) ok = failed(e, "The pause of BitLocker", r);
        break;
    }
    case WD_BL_RESUME: {
        wchar_t file[WD_BL_KEYS][WD_BL_ID];
        uint32_t bad = 0;
        if (b->locked) { ok = wd_fail(e, "locked", "The drive is locked."); break; }
        /* with only a TPM, a new main board or a cleared TPM takes all files */
        if (!b->n_keys && !b->password && !keys(v, KEY_FILE, file, &bad)) { ok = bad ? failed(e, "The read of the keys", bad) : wd_fail(e, "check", "The drive has no recovery key and no password."); break; }
        r = call(v, L"EnableKeyProtectors", NULL, 0);
        if (r) ok = failed(e, "The start of the protection", r);
        break;
    }
    }
    SecureZeroMemory(secret, sizeof secret);
    SecureZeroMemory(b->secret, sizeof b->secret);
    /* what is true now, after a change */
    if (ok && b->step != WD_BL_READ && b->step != WD_BL_KEY && b->step != WD_BL_PREPARE) {
        WdErr no = { 0 };
        ok = state(v, b, &no) || wd_fail(e, "engine", "The change is made, but Windows doesn't tell the new state.");
    }
    if (!ok) SecureZeroMemory(b->key, sizeof b->key);
    return ok;
}

/* ---- the request and the answer ------------------------------------------------------------------------------------------ */

bool wd_bl_read(const JsonNode *a, WdBl *b, WdErr *e) {
    static const struct { const char *word; WdBlStep step; bool secret, id; } all[] = {
        { "read", WD_BL_READ }, { "key", WD_BL_KEY }, { "unlock", WD_BL_UNLOCK, true }, { "lock", WD_BL_LOCK }, { "prepare", WD_BL_PREPARE }, { "cancel", WD_BL_CANCEL },
        { "encrypt", WD_BL_ENCRYPT, true, true }, { "decrypt", WD_BL_DECRYPT }, { "pause", WD_BL_PAUSE }, { "resume", WD_BL_RESUME },
    };
    const char *word = json_get_str(a, "step"), *secret = json_get_str(a, "secret"), *id = json_get_str(a, "id");
    const JsonNode *full = json_get(a, "full");
    int k = -1;
    for (int i = 0; word && i < (int)(sizeof all / sizeof *all); i++) if (!strcmp(all[i].word, word)) k = i;
    if (k < 0) return wd_fail(e, "protocol", "The step isn't known.");
    b->step = all[k].step;
    if ((json_get(a, "secret") && (!all[k].secret || !secret)) || (json_get(a, "id") && (!all[k].id || !id)) || (all[k].id && !id) || (full && !all[k].id)) return wd_fail(e, "protocol", "The request has an unknown member.");
    if (b->step == WD_BL_UNLOCK && (!secret || !*secret)) return wd_fail(e, "protocol", "The request has no password.");
    if ((secret && strlen(secret) >= sizeof b->secret) || (id && strlen(id) >= sizeof b->want)) return wd_fail(e, "protocol", "The password isn't valid.");
    snprintf(b->secret, sizeof b->secret, "%s", secret ? secret : "");
    snprintf(b->want, sizeof b->want, "%s", id ? id : "");
    b->full = full && full->type == JSON_TRUE;
    return true;
}

void wd_bl_answer(WdBuf *out, const WdBl *b) {
    static const char *const word[] = { "off", "on", "encrypting", "decrypting", "encrypting", "decrypting" };
    wd_put(out, ",\"state\":\"%s\",\"percent\":%u,\"stands\":%s,\"protects\":%s,\"restart\":%s,\"drive\":\"%s\",\"tpm\":%s,\"password\":%s,\"keys\":[", b->locked ? "locked" : b->conversion < 6 ? word[b->conversion] : "unknown",
           b->percent, b->conversion == 4 || b->conversion == 5 ? "true" : "false", b->protects ? "true" : "false", b->restart ? "true" : "false", b->type == 0 ? "windows" : b->type == 2 ? "removable" : "fixed",
           b->tpm ? "true" : "false", b->password ? "true" : "false");
    for (int i = 0; i < b->n_keys; i++) wd_put(out, "%s{\"id\":\"%ls\"%s%ls%s}", i ? "," : "", b->id[i], b->key[i][0] ? ",\"key\":\"" : "", b->key[i], b->key[i][0] ? "\"" : "");
    wd_put(out, "]");
}

/* ---- Windows ------------------------------------------------------------------------------------------------------------ */

typedef struct Wmi { IWbemLocator *l; IWbemServices *s; IWbemClassObject *cls; BSTR path; } Wmi;

/* 1: the text has only what an ID or a key has, so it goes into JSON as it is. */
static bool plain(const wchar_t *s) {
    for (; *s; s++) if (!(iswalnum(*s) && *s < 128) && !wcschr(L"{}-", *s)) return false;
    return true;
}
static uint32_t wmi_call(WdBlVol *v, const wchar_t *method, WdBlArg *a, int n) {
    Wmi *w = v->self;
    IWbemClassObject *in_class = NULL, *in = NULL, *out = NULL;
    BSTR m = SysAllocString(method);
    HRESULT r = m ? IWbemClassObject_GetMethod(w->cls, method, 0, &in_class, NULL) : E_OUTOFMEMORY;
    if (SUCCEEDED(r) && in_class) r = IWbemClassObject_SpawnInstance(in_class, 0, &in);
    for (int i = 0; SUCCEEDED(r) && i < n; i++) {
        VARIANT x;
        if (a[i].out) continue;
        VariantInit(&x);
        if (a[i].kind == WD_BL_TEXT) { x.vt = VT_BSTR; x.bstrVal = SysAllocString(a[i].text); if (!x.bstrVal) r = E_OUTOFMEMORY; }
        else if (a[i].kind == WD_BL_FLAG) { x.vt = VT_BOOL; x.boolVal = a[i].number ? VARIANT_TRUE : VARIANT_FALSE; }
        else { x.vt = VT_I4; x.lVal = (LONG)a[i].number; }
        if (SUCCEEDED(r)) r = in ? IWbemClassObject_Put(in, a[i].name, 0, &x, 0) : WBEM_E_INVALID_METHOD_PARAMETERS;
        if (x.vt == VT_BSTR && x.bstrVal) SecureZeroMemory(x.bstrVal, SysStringByteLen(x.bstrVal));
        VariantClear(&x);
    }
    if (SUCCEEDED(r)) r = IWbemServices_ExecMethod(w->s, w->path, m, 0, NULL, in, &out, NULL);
    if (SUCCEEDED(r)) {
        VARIANT x;
        VariantInit(&x);
        r = out ? IWbemClassObject_Get(out, L"ReturnValue", 0, &x, NULL, NULL) : E_UNEXPECTED;
        if (SUCCEEDED(r)) r = x.vt == VT_I4 ? (HRESULT)x.lVal : E_UNEXPECTED;
        VariantClear(&x);
    }
    for (int i = 0; !r && i < n; i++) {
        VARIANT x;
        if (!a[i].out) continue;
        VariantInit(&x);
        if (FAILED(IWbemClassObject_Get(out, a[i].name, 0, &x, NULL, NULL))) r = E_UNEXPECTED;
        else if (a[i].kind == WD_BL_NUMBER) { if (x.vt == VT_I4) a[i].number = (uint32_t)x.lVal; else r = E_UNEXPECTED; }
        else if (a[i].kind == WD_BL_TEXT) {
            if (x.vt == VT_BSTR && x.bstrVal && wcslen(x.bstrVal) < (size_t)a[i].cap && plain(x.bstrVal)) wcscpy(a[i].text, x.bstrVal);
            else r = E_UNEXPECTED;
            if (x.vt == VT_BSTR && x.bstrVal) SecureZeroMemory(x.bstrVal, SysStringByteLen(x.bstrVal));
        } else {
            a[i].number = 0;
            LONG lo = 0, hi = -1;
            if (x.vt == (VT_ARRAY | VT_BSTR) && SUCCEEDED(SafeArrayGetLBound(x.parray, 1, &lo)) && SUCCEEDED(SafeArrayGetUBound(x.parray, 1, &hi)))
                for (LONG k = lo; k <= hi && a[i].number < WD_BL_KEYS; k++) {
                    BSTR s = NULL;
                    if (SUCCEEDED(SafeArrayGetElement(x.parray, &k, &s)) && s && wcslen(s) < WD_BL_ID && plain(s)) wcscpy(a[i].list[a[i].number++], s);
                    SysFreeString(s);
                }
        }
        VariantClear(&x);
    }
    if (out) IWbemClassObject_Release(out);
    if (in) IWbemClassObject_Release(in);
    if (in_class) IWbemClassObject_Release(in_class);
    SysFreeString(m);
    return (uint32_t)r;
}

static void wmi_close(Wmi *w) {
    SysFreeString(w->path);
    if (w->cls) IWbemClassObject_Release(w->cls);
    if (w->s) IWbemServices_Release(w->s);
    if (w->l) IWbemLocator_Release(w->l);
    memset(w, 0, sizeof *w);
}
static BSTR text_of(IWbemClassObject *o, const wchar_t *name) {
    VARIANT x;
    VariantInit(&x);
    if (SUCCEEDED(IWbemClassObject_Get(o, name, 0, &x, NULL, NULL)) && x.vt == VT_BSTR) return x.bstrVal;      /* the caller frees it */
    VariantClear(&x);
    return NULL;
}

bool wd_bl_run(const wchar_t *volume, WdBl *b, WdErr *e) {
    Wmi w = { 0 };
    WdBlVol v = { .self = &w, .type = -1, .call = wmi_call };
    IEnumWbemClassObject *rows = NULL;
    BSTR space = SysAllocString(L"ROOT\\CIMV2\\Security\\MicrosoftVolumeEncryption"), name = SysAllocString(L"Win32_EncryptableVolume");
    HRESULT r = CoCreateInstance(&CLSID_WbemLocator, NULL, CLSCTX_INPROC_SERVER, &IID_IWbemLocator, (void **)&w.l);
    if (SUCCEEDED(r)) r = IWbemLocator_ConnectServer(w.l, space, NULL, NULL, NULL, 0, NULL, NULL, &w.s);
    if (SUCCEEDED(r)) r = CoSetProxyBlanket((IUnknown *)w.s, RPC_C_AUTHN_WINNT, RPC_C_AUTHZ_NONE, NULL, RPC_C_AUTHN_LEVEL_PKT_PRIVACY, RPC_C_IMP_LEVEL_IMPERSONATE, NULL, EOAC_NONE);
    if (SUCCEEDED(r)) r = IWbemServices_GetObject(w.s, name, 0, NULL, &w.cls, NULL);
    if (SUCCEEDED(r)) r = IWbemServices_CreateInstanceEnum(w.s, name, WBEM_FLAG_FORWARD_ONLY | WBEM_FLAG_RETURN_IMMEDIATELY, NULL, &rows);
    if (SUCCEEDED(r)) CoSetProxyBlanket((IUnknown *)rows, RPC_C_AUTHN_WINNT, RPC_C_AUTHZ_NONE, NULL, RPC_C_AUTHN_LEVEL_PKT_PRIVACY, RPC_C_IMP_LEVEL_IMPERSONATE, NULL, EOAC_NONE);
    while (SUCCEEDED(r) && !w.path) {
        IWbemClassObject *o = NULL;
        ULONG got = 0;
        r = IEnumWbemClassObject_Next(rows, 30000, 1, &o, &got);
        if (r != WBEM_S_NO_ERROR || !got) break;
        BSTR id = text_of(o, L"DeviceID");
        if (id && !_wcsicmp(id, volume)) {
            VARIANT x;
            VariantInit(&x);
            if (SUCCEEDED(IWbemClassObject_Get(o, L"VolumeType", 0, &x, NULL, NULL)) && x.vt == VT_I4) v.type = (int)x.lVal;
            w.path = text_of(o, L"__PATH");
            VariantClear(&x);
        }
        SysFreeString(id);
        IWbemClassObject_Release(o);
    }
    if (rows) IEnumWbemClassObject_Release(rows);
    SysFreeString(space);
    SysFreeString(name);
    bool ok = FAILED(r) ? wd_fail(e, "unsupported", "Windows has no BitLocker here (0x%08lx).", r)
            : !w.path || v.type < 0 || v.type > 2 ? wd_fail(e, "unsupported", "BitLocker can't use this drive.") : wd_bl_work(&v, b, e);
    wmi_close(&w);
    return ok;
}
