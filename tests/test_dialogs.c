/* ConquerorDialog.dll (src/plat/win/apps/dialog_shim.c), loaded directly and with no registration, and the registration
 * itself (src/plat/win/dialogs.c) under a test key. This program is also the picker: the DLL starts it with "--picker
 * --pipe <name>", and FAKE_PICKER tells it what the user does. CONQUEROR_TEST_WINDOWS=1 also tests the fallback, which
 * shows the dialog of Windows for a moment. */
#define COBJMACROS
#include "test.h"
#include "plat/plat_dialogs.h"
#include "json.h"
#include <shlobj.h>
#include <shobjidl.h>
#include <stdlib.h>

/* ---- the picker --------------------------------------------------------------------------------------------------- */

static HANDLE pipe_;

static void say(const char *s) {
    DWORD len = (DWORD)strlen(s), n;
    WriteFile(pipe_, &len, 4, &n, NULL);
    WriteFile(pipe_, s, len, &n, NULL);
}
static JsonNode *hear(void) {
    DWORD len, n, got = 0;
    if (!ReadFile(pipe_, &len, 4, &n, NULL) || n != 4 || len > 1 << 20) return NULL;
    char *s = malloc(len);
    while (got < len) { if (!ReadFile(pipe_, s + got, len - got, &n, NULL) || !n) break; got += n; }
    JsonNode *m = got == len ? json_parse(s, len) : NULL;
    free(s);
    return m;
}
/* The answer to an event. The state messages before it must come first. *name gets the last file name of the app. */
static int answer(char *name, size_t cap) {
    for (;;) {
        JsonNode *m = hear();
        if (!m) return -1;
        const char *t = json_get_str(m, "type"), *s = json_get_str(m, "name");
        if (name && s) snprintf(name, cap, "%s", s);
        int r = !strcmp(t, "answer") ? (int)json_get_num(m, "r", -9) : !strcmp(t, "close") ? -2 : -3;
        json_free(m);
        if (r != -3) return r;
    }
}

static int picker(const wchar_t *name) {
    char todo[64] = "", dir[600], msg[1600], last[200] = "";
    GetEnvironmentVariableA("FAKE_PICKER", todo, sizeof todo);
    GetEnvironmentVariableA("FAKE_DIR", dir, sizeof dir);   /* with double backslashes */
    if (!strcmp(todo, "nopipe")) return 2;
    pipe_ = CreateNamedPipeW(name, PIPE_ACCESS_DUPLEX, PIPE_TYPE_BYTE | PIPE_WAIT, 1, 65536, 65536, 0, NULL);
    ConnectNamedPipe(pipe_, NULL);
    JsonNode *open = hear();
    if (!open || json_get_num(open, "v", 0) != 1) return 3;
    say("{\"type\":\"ready\"}");
    if (!strcmp(todo, "die")) return 4;
    if (!strcmp(todo, "cancel")) { say("{\"type\":\"cancel\"}"); hear(); return 0; }
    bool save = !strcmp(json_get_str(open, "mode"), "save");
    snprintf(msg, sizeof msg, "{\"type\":\"folder\",\"id\":1,\"path\":\"%s\"}", dir);
    say(msg);
    if (answer(NULL, 0) != 1) return 5;
    if (!strcmp(todo, "veto")) {
        snprintf(msg, sizeof msg, "{\"type\":\"folder\",\"id\":2,\"path\":\"%s\\\\sub\"}", dir);
        say(msg);
        if (answer(NULL, 0) != 0) return 6;
        say("{\"type\":\"cancel\"}");
        hear();
        return 0;
    }
    if (!strcmp(todo, "wait")) {   /* the app gets an event, and the user does nothing more */
        say("{\"type\":\"ctl_button\",\"id\":3,\"ctl\":5}");
        while (answer(NULL, 0) != -1) { }
        return 0;
    }
    if (!strcmp(todo, "close")) {
        say("{\"type\":\"ctl_button\",\"id\":3,\"ctl\":5}");
        return answer(NULL, 0) == -2 ? 0 : 7;
    }
    if (!save) {
        snprintf(msg, sizeof msg, "{\"type\":\"selection\",\"id\":3,\"paths\":[\"%s\\\\one.txt\"],\"name\":\"one.txt\"}", dir);
        say(msg);
        answer(NULL, 0);
        say("{\"type\":\"type\",\"id\":4,\"index\":2}");
        answer(NULL, 0);
        say("{\"type\":\"ctl_check\",\"id\":5,\"ctl\":6,\"on\":1}");
        answer(NULL, 0);
        snprintf(msg, sizeof msg, "{\"type\":\"accept\",\"id\":6,\"index\":2,\"name\":\"one.txt\",\"paths\":[\"%s\\\\one.txt\",\"%s\\\\two.txt\"]}", dir, dir);
        say(msg);
        return answer(NULL, 0) == 1 ? 0 : 8;
    }
    /* Save: the app refuses the first name and gives a better one, then it accepts */
    snprintf(msg, sizeof msg, "{\"type\":\"accept\",\"id\":3,\"index\":1,\"name\":\"bad.txt\",\"paths\":[\"%s\\\\bad.txt\"]}", dir);
    say(msg);
    if (answer(last, sizeof last) != 0 || strcmp(last, "better.txt")) return 9;
    snprintf(msg, sizeof msg, "{\"type\":\"overwrite\",\"id\":4,\"name\":\"one.txt\",\"paths\":[\"%s\\\\one.txt\"]}", dir);
    say(msg);
    if (answer(NULL, 0) != FDEOR_ACCEPT) return 10;
    snprintf(msg, sizeof msg, "{\"type\":\"accept\",\"id\":5,\"index\":1,\"name\":\"better.txt\",\"paths\":[\"%s\\\\better.txt\"]}", dir);
    say(msg);
    return answer(NULL, 0) == 1 ? 0 : 11;
}

/* ---- the app ------------------------------------------------------------------------------------------------------ */

typedef struct Events { IFileDialogEvents ev; IFileDialogControlEvents ctl; LONG refs; char log[400]; bool veto_sub, close, twice, quit, crash; DWORD first; } Events;
static Events E;
#define LOG(s) strcat_s(E.log, sizeof E.log, s " ")

static HRESULT STDMETHODCALLTYPE ev_qi(IFileDialogEvents *t, REFIID iid, void **out) {
    (void)t;
    *out = IsEqualIID(iid, &IID_IFileDialogControlEvents) ? (void *)&E.ctl :
           IsEqualIID(iid, &IID_IUnknown) || IsEqualIID(iid, &IID_IFileDialogEvents) ? (void *)&E.ev : NULL;
    if (!*out) return E_NOINTERFACE;
    E.refs++;
    return S_OK;
}
static ULONG STDMETHODCALLTYPE ev_ref(IFileDialogEvents *t) { (void)t; return (ULONG)++E.refs; }
static ULONG STDMETHODCALLTYPE ev_rel(IFileDialogEvents *t) { (void)t; return (ULONG)--E.refs; }
static HRESULT STDMETHODCALLTYPE ev_ok(IFileDialogEvents *t, IFileDialog *d) {
    (void)t;
    IShellItem *it = NULL;
    IOleWindow *w = NULL;
    HWND h = NULL;
    LOG("ok");
    LPWSTR name = NULL;
    IFileDialog_GetFileName(d, &name);
    bool bad = name && !wcscmp(name, L"bad.txt");
    CoTaskMemFree(name);
    if (SUCCEEDED(IFileDialog_GetResult(d, &it))) { LOG("result"); IShellItem_Release(it); }
    if (SUCCEEDED(IFileDialog_QueryInterface(d, &IID_IOleWindow, (void **)&w))) { IOleWindow_GetWindow(w, &h); IOleWindow_Release(w); }
    if (h) LOG("window");
    if (E.twice) { E.twice = false; IFileDialog_Unadvise(d, E.first); }
    if (bad) { IFileDialog_SetFileName(d, L"better.txt"); return S_FALSE; }
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE ev_changing(IFileDialogEvents *t, IFileDialog *d, IShellItem *it) {
    (void)t; (void)d;
    LOG("changing");
    LPWSTR p = NULL;
    IShellItem_GetDisplayName(it, SIGDN_FILESYSPATH, &p);
    bool sub = p && wcslen(p) > 4 && !wcscmp(p + wcslen(p) - 4, L"\\sub");
    CoTaskMemFree(p);
    return sub ? E_FAIL : S_OK;
}
static HRESULT STDMETHODCALLTYPE ev_folder(IFileDialogEvents *t, IFileDialog *d) { (void)t; (void)d; LOG("folder"); return S_OK; }
static HRESULT STDMETHODCALLTYPE ev_sel(IFileDialogEvents *t, IFileDialog *d) {
    (void)t;
    IShellItem *it = NULL;
    LOG("selection");
    if (SUCCEEDED(IFileDialog_GetCurrentSelection(d, &it))) { LOG("item"); IShellItem_Release(it); }
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE ev_share(IFileDialogEvents *t, IFileDialog *d, IShellItem *i, FDE_SHAREVIOLATION_RESPONSE *r) { (void)t; (void)d; (void)i; (void)r; return E_NOTIMPL; }
static HRESULT STDMETHODCALLTYPE ev_type(IFileDialogEvents *t, IFileDialog *d) {
    (void)t;
    UINT i = 0;
    IFileDialog_GetFileTypeIndex(d, &i);
    if (i == 2) LOG("type2");
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE ev_over(IFileDialogEvents *t, IFileDialog *d, IShellItem *i, FDE_OVERWRITE_RESPONSE *r) {
    (void)t; (void)d; (void)i;
    LOG("overwrite");
    *r = FDEOR_ACCEPT;
    return S_OK;
}
static IFileDialogEventsVtbl ev_vtbl = { ev_qi, ev_ref, ev_rel, ev_ok, ev_changing, ev_folder, ev_sel, ev_share, ev_type, ev_over };

static HRESULT STDMETHODCALLTYPE ce_qi(IFileDialogControlEvents *t, REFIID iid, void **out) { (void)t; return ev_qi(&E.ev, iid, out); }
static ULONG STDMETHODCALLTYPE ce_ref(IFileDialogControlEvents *t) { (void)t; return (ULONG)++E.refs; }
static ULONG STDMETHODCALLTYPE ce_rel(IFileDialogControlEvents *t) { (void)t; return (ULONG)--E.refs; }
static HRESULT STDMETHODCALLTYPE ce_item(IFileDialogControlEvents *t, IFileDialogCustomize *c, DWORD a, DWORD b) { (void)t; (void)c; (void)a; (void)b; return S_OK; }
static HRESULT STDMETHODCALLTYPE ce_button(IFileDialogControlEvents *t, IFileDialogCustomize *c, DWORD id) {
    (void)t; (void)id;
    IFileDialog *d = NULL;
    LOG("button");
    if (E.quit) { E.quit = false; PostQuitMessage(-1); }
    if (E.crash) { E.crash = false; RaiseException(EXCEPTION_ACCESS_VIOLATION, 0, 0, NULL); }
    if (E.close && SUCCEEDED(IFileDialogCustomize_QueryInterface(c, &IID_IFileDialog, (void **)&d))) {
        IFileDialog_Close(d, (HRESULT)0x80041234);
        IFileDialog_Release(d);
    }
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE ce_check(IFileDialogControlEvents *t, IFileDialogCustomize *c, DWORD id, BOOL on) {
    (void)t;
    BOOL now = FALSE;
    IFileDialogCustomize_GetCheckButtonState(c, id, &now);
    if (on && now) LOG("checked");
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE ce_active(IFileDialogControlEvents *t, IFileDialogCustomize *c, DWORD id) { (void)t; (void)c; (void)id; return S_OK; }
static IFileDialogControlEventsVtbl ce_vtbl = { ce_qi, ce_ref, ce_rel, ce_item, ce_button, ce_check, ce_active };

typedef HRESULT (STDAPICALLTYPE *GetClassFn)(REFCLSID, REFIID, void **);
typedef HRESULT (STDAPICALLTYPE *CanUnloadFn)(void);
static GetClassFn get_class;
static CanUnloadFn can_unload;
static wchar_t dir_w[MAX_PATH * 2];
static HWND owner;

static void make(bool save, REFIID iid, void **out, DWORD *cookie, IFileDialog **d) {
    IClassFactory *f = NULL;
    *out = NULL;
    memset(E.log, 0, sizeof E.log);
    E.ev.lpVtbl = &ev_vtbl;
    E.ctl.lpVtbl = &ce_vtbl;
    CHECK(SUCCEEDED(get_class(save ? &CLSID_FileSaveDialog : &CLSID_FileOpenDialog, &IID_IClassFactory, (void **)&f)));
    if (!f) return;
    CHECK(SUCCEEDED(IClassFactory_CreateInstance(f, NULL, iid, out)));
    IClassFactory_Release(f);
    if (!*out) return;
    IUnknown_QueryInterface((IUnknown *)*out, &IID_IFileDialog, (void **)d);
    COMDLG_FILTERSPEC types[2] = { { L"Text", L"*.txt" }, { L"All", L"*.*" } };
    CHECK(IFileDialog_SetFileTypes(*d, 2, types) == S_OK);
    CHECK(IFileDialog_Advise(*d, &E.ev, cookie) == S_OK);
    IFileDialogCustomize *c = NULL;
    CHECK(SUCCEEDED(IFileDialog_QueryInterface(*d, &IID_IFileDialogCustomize, (void **)&c)));
    CHECK(IFileDialogCustomize_AddPushButton(c, 5, L"&Do it") == S_OK);
    CHECK(IFileDialogCustomize_AddCheckButton(c, 6, L"&Read only", FALSE) == S_OK);
    CHECK(FAILED(IFileDialogCustomize_AddCheckButton(c, 6, L"twice", FALSE)));
    IFileDialogCustomize_Release(c);
}
static void done(void *obj, IFileDialog *d, DWORD cookie) {
    CHECK(IFileDialog_Unadvise(d, cookie) == S_OK);
    IFileDialog_Release(d);
    IUnknown_Release((IUnknown *)obj);
    CHECK(E.refs == 0);
    CHECK(can_unload() == S_OK);
}
static void user(const char *what) { SetEnvironmentVariableA("FAKE_PICKER", what); }

TEST(open_many) {
    IFileOpenDialog *o;
    IFileDialog *d;
    DWORD cookie;
    make(false, &IID_IFileOpenDialog, (void **)&o, &cookie, &d);
    FILEOPENDIALOGOPTIONS opt;
    IFileOpenDialog_GetOptions(o, &opt);
    IFileOpenDialog_SetOptions(o, opt | FOS_ALLOWMULTISELECT | FOS_DONTADDTORECENT);
    user("open");
    CHECK(IFileOpenDialog_Show(o, owner) == S_OK);
    CHECK(!strcmp(E.log, "changing folder selection item type2 checked ok window "));   /* two results: no GetResult */
    IShellItemArray *a = NULL;
    DWORD n = 0;
    CHECK(SUCCEEDED(IFileOpenDialog_GetResults(o, &a)) && SUCCEEDED(IShellItemArray_GetCount(a, &n)) && n == 2);
    IShellItem *it = NULL;
    LPWSTR p = NULL;
    wchar_t want[MAX_PATH * 2];
    swprintf(want, MAX_PATH * 2, L"%ls\\two.txt", dir_w);
    if (a && SUCCEEDED(IShellItemArray_GetItemAt(a, 1, &it))) {
        IShellItem_GetDisplayName(it, SIGDN_FILESYSPATH, &p);
        CHECK(p && !_wcsicmp(p, want));
        CoTaskMemFree(p);
        IShellItem_Release(it);
    }
    if (a) IShellItemArray_Release(a);
    UINT i = 0;
    CHECK(IFileOpenDialog_GetFileTypeIndex(o, &i) == S_OK && i == 2);
    CHECK(IsWindowEnabled(owner));
    done(o, d, cookie);
}

TEST(save_new_file) {
    IFileSaveDialog *o;
    IFileDialog *d;
    DWORD cookie;
    make(true, &IID_IFileSaveDialog, (void **)&o, &cookie, &d);
    IFileSaveDialog_SetFileName(o, L"start.txt");
    user("save");
    CHECK(IFileSaveDialog_Show(o, owner) == S_OK);
    CHECK(!strcmp(E.log, "changing folder ok result window overwrite ok result window "));
    IShellItem *it = NULL;
    LPWSTR p = NULL;
    CHECK(IFileSaveDialog_GetResult(o, &it) == S_OK);   /* the file does not exist */
    if (it) {
        IShellItem_GetDisplayName(it, SIGDN_FILESYSPATH, &p);
        CHECK(p && wcsstr(p, L"\\better.txt"));
        CoTaskMemFree(p);
        IShellItem_Release(it);
    }
    done(o, d, cookie);
}

/* A sink that removes itself in an event: the next sink gets the event too. */
TEST(two_sinks) {
    IFileDialog *o, *d;
    DWORD cookie, second;
    make(true, &IID_IFileDialog, (void **)&o, &cookie, &d);
    CHECK(IFileDialog_Advise(d, &E.ev, &second) == S_OK);
    E.first = cookie;
    E.twice = true;
    user("save");
    CHECK(IFileDialog_Show(o, owner) == S_OK);
    CHECK(!strncmp(E.log, "changing changing folder folder ok result window ok result window ", 66));
    done(o, d, second);
}

/* The app ends with the code -1 while the picker shows: its WM_QUIT must come back, and Show must not say that there is a file. */
TEST(quit_in_show) {
    IFileDialog *o, *d;
    DWORD cookie;
    MSG m;
    make(false, &IID_IFileDialog, (void **)&o, &cookie, &d);
    user("wait");
    E.quit = true;
    CHECK(IFileDialog_Show(o, owner) == HRESULT_FROM_WIN32(ERROR_CANCELLED));
    CHECK(PeekMessageW(&m, NULL, WM_QUIT, WM_QUIT, PM_REMOVE) && m.message == WM_QUIT && (int)m.wParam == -1);
    CHECK(IsWindowEnabled(owner));
    done(o, d, cookie);
}

TEST(cancel_veto_close) {
    IFileDialog *o, *d;
    DWORD cookie;
    make(false, &IID_IFileDialog, (void **)&o, &cookie, &d);
    user("cancel");
    CHECK(IFileDialog_Show(o, owner) == HRESULT_FROM_WIN32(ERROR_CANCELLED));
    IShellItem *it = NULL;
    CHECK(FAILED(IFileDialog_GetResult(o, &it)));
    user("veto");
    CHECK(IFileDialog_Show(o, owner) == HRESULT_FROM_WIN32(ERROR_CANCELLED));
    user("close");
    E.close = true;
    CHECK(IFileDialog_Show(o, owner) == (HRESULT)0x80041234);
    E.close = false;
    CHECK(IsWindowEnabled(owner));
    done(o, d, cookie);
}

static HWND box_of(HWND h) {
    HWND b = NULL;
    while ((b = FindWindowExW(h, b, NULL, NULL)) != NULL) {
        wchar_t cls[32] = L"";
        GetClassNameW(b, cls, 32);
        if (!wcscmp(cls, L"Button") && (GetWindowLongW(b, GWL_STYLE) & BS_TYPEMASK) == BS_AUTOCHECKBOX) return b;
        HWND in = box_of(b);
        if (in) return in;
    }
    return NULL;
}

static void CALLBACK close_real(HWND h, UINT m, UINT_PTR id, DWORD t) {
    (void)h; (void)m; (void)t;
    HWND w = NULL;
    while ((w = FindWindowExW(NULL, w, L"#32770", NULL)) != NULL) {
        DWORD pid;
        GetWindowThreadProcessId(w, &pid);
        if (pid == GetCurrentProcessId() && IsWindowVisible(w)) {
            HWND box = box_of(w);
            if (box) { SendMessageW(box, BM_CLICK, 0, 0); LOG("box"); }
            PostMessageW(w, WM_COMMAND, IDCANCEL, 0); LOG("windows"); KillTimer(NULL, id); return; }
    }
}

#define ROOT L"Software\\ConquerorTestDialogs"

TEST(fallback) {
    char v[4];
    if (!GetEnvironmentVariableA("CONQUEROR_TEST_WINDOWS", v, 4)) { printf("  skipped (CONQUEROR_TEST_WINDOWS)\n"); return; }
    const char *ways[] = { "die", "nopipe", "wait" };
    HKEY own = NULL;   /* the DLL counts failures: in a key of this test, not in the one of the user */
    RegCreateKeyExW(HKEY_CURRENT_USER, ROOT, 0, NULL, 0, KEY_ALL_ACCESS, NULL, &own, NULL);
    CHECK(own && RegOverridePredefKey(HKEY_CURRENT_USER, own) == ERROR_SUCCESS);
    for (int i = 0; i < 3; i++) {
        E.crash = i == 2;   /* a fault in an event of the app: the picker must end, and the Windows dialog comes */
        IFileDialog *o, *d;
        DWORD cookie;
        make(false, &IID_IFileDialog, (void **)&o, &cookie, &d);
        user(ways[i]);
        SetTimer(NULL, 0, 200, close_real);
        CHECK(IFileDialog_Show(o, owner) == HRESULT_FROM_WIN32(ERROR_CANCELLED));
        CHECK(strstr(E.log, "windows") != NULL);
        if (strstr(E.log, "box")) {   /* what the user did in the Windows dialog comes back, not our copy */
            BOOL on = FALSE;
            IFileDialogCustomize *c = NULL;
            IFileDialog_QueryInterface(d, &IID_IFileDialogCustomize, (void **)&c);
            CHECK(c && IFileDialogCustomize_GetCheckButtonState(c, 6, &on) == S_OK && on);
            if (c) IFileDialogCustomize_Release(c);
        } else CHECK(!"no check box in the Windows dialog");
        if (i == 2) {   /* the fault left the event: only the two references of that call stay */
            IFileDialogEvents_Release(&E.ev);
            IFileDialogControlEvents_Release(&E.ctl);
        }
        done(o, d, cookie);
        wchar_t exe[MAX_PATH];
        GetModuleFileNameW(NULL, exe, MAX_PATH);
        plat_dialogs_exclude(exe, false);   /* the DLL counted the failure of this program */
    }
    RegOverridePredefKey(HKEY_CURRENT_USER, NULL);
    if (own) RegCloseKey(own);
    RegDeleteTreeW(HKEY_CURRENT_USER, ROOT);
}

/* ---- the registration ----------------------------------------------------------------------------------------------- */

#define OPEN_KEY ROOT L"\\CLSID\\{DC1C5A9C-E88A-4dde-A5A1-60F82A20AEF7}"
#define SAVE_KEY ROOT L"\\CLSID\\{C0B4E2F3-BA21-4773-8DBA-335EC946EB8B}"

static bool text_at(const wchar_t *key, const wchar_t *name, wchar_t *out) {
    DWORD n = 1000 * sizeof(wchar_t);
    out[0] = 0;
    return RegGetValueW(HKEY_CURRENT_USER, key, name, RRF_RT_REG_SZ, NULL, out, &n) == ERROR_SUCCESS;
}
static void count_app(void *ctx, const wchar_t *exe, bool failed) { (void)exe; if (!failed) ++*(int *)ctx; }

TEST(registration) {
    wchar_t v[1000];
    RegDeleteTreeW(HKEY_CURRENT_USER, ROOT);
    plat_dialogs_test_root(ROOT);
    CHECK(plat_dialogs_available());
    CHECK(plat_dialogs_state() == PLAT_DIALOGS_OFF);
    /* an earlier value of another program must come back */
    RegSetKeyValueW(HKEY_CURRENT_USER, OPEN_KEY L"\\InprocServer32", NULL, REG_SZ, L"C:\\other.dll", 26);
    RegSetKeyValueW(HKEY_CURRENT_USER, OPEN_KEY, L"Note", REG_SZ, L"x", 4);
    CHECK(plat_dialogs_set() == PLAT_ERR_SUCCESS);
    CHECK(plat_dialogs_state() == PLAT_DIALOGS_ON);
    CHECK(text_at(OPEN_KEY L"\\InprocServer32", NULL, v) && wcsstr(v, L"\\ConquerorDialog-"));
    CHECK(text_at(OPEN_KEY L"\\InprocServer32", L"ThreadingModel", v) && !_wcsicmp(v, L"Apartment"));
    CHECK(plat_dialogs_set() == PLAT_ERR_SUCCESS);   /* twice: the saved copy stays */
    RegSetKeyValueW(HKEY_CURRENT_USER, OPEN_KEY L"\\InprocServer32", NULL, REG_SZ, L"C:\\gone\\ConquerorDialog-0.1.dll", 66);
    CHECK(plat_dialogs_state() == PLAT_DIALOGS_RESET);
    plat_dialogs_repair();
    CHECK(plat_dialogs_state() == PLAT_DIALOGS_ON);
    /* another program takes the Save dialog later: the undo leaves it */
    RegSetKeyValueW(HKEY_CURRENT_USER, SAVE_KEY L"\\InprocServer32", NULL, REG_SZ, L"C:\\later.dll", 26);
    CHECK(plat_dialogs_undo() == PLAT_ERR_SUCCESS);
    CHECK(plat_dialogs_state() == PLAT_DIALOGS_OFF);
    CHECK(text_at(SAVE_KEY L"\\InprocServer32", NULL, v) && !wcscmp(v, L"C:\\later.dll"));
    RegDeleteTreeW(HKEY_CURRENT_USER, SAVE_KEY);
    CHECK(text_at(OPEN_KEY L"\\InprocServer32", NULL, v) && !wcscmp(v, L"C:\\other.dll"));
    CHECK(!text_at(OPEN_KEY L"\\InprocServer32", L"ThreadingModel", v));
    CHECK(text_at(OPEN_KEY, L"Note", v));
    CHECK(!text_at(ROOT L"\\CLSID\\{C0B4E2F3-BA21-4773-8DBA-335EC946EB8B}\\InprocServer32", NULL, v));
    int n = 0;
    CHECK(plat_dialogs_exclude(L"C:\\a\\app.exe", true) == PLAT_ERR_SUCCESS);
    plat_dialogs_apps(count_app, &n);
    CHECK(n == 1);
    CHECK(plat_dialogs_exclude(L"C:\\a\\app.exe", false) == PLAT_ERR_SUCCESS);
    CHECK(plat_dialogs_exclude(L"C:\\a\\app.exe", false) == PLAT_ERR_SUCCESS);
    plat_dialogs_test_root(NULL);
    RegDeleteTreeW(HKEY_CURRENT_USER, ROOT);
}

int wmain(int argc, wchar_t **argv) {
    if (argc == 4 && !wcscmp(argv[1], L"--picker")) return picker(argv[3]);
    CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    fx_begin(L"dialogs");
    fx_file(L"one.txt", "1");
    fx_file(L"two.txt", "2");
    fx_dir(L"sub");
    GetLongPathNameW(fixture_root, dir_w, MAX_PATH * 2);
    char u[600], esc[600];
    int k = 0;
    WideCharToMultiByte(CP_UTF8, 0, dir_w, -1, u, sizeof u, NULL, NULL);
    for (char *s = u; *s && k < 596; s++) { if (*s == '\\') esc[k++] = '\\'; esc[k++] = *s; }
    esc[k] = 0;
    SetEnvironmentVariableA("FAKE_DIR", esc);
    wchar_t exe[MAX_PATH * 2], dll[MAX_PATH * 2];
    GetModuleFileNameW(NULL, exe, MAX_PATH * 2);
    SetEnvironmentVariableW(L"CONQUEROR_DIALOG_EXE", exe);
    owner = CreateWindowExW(0, L"STATIC", L"owner", WS_POPUP, 0, 0, 10, 10, NULL, NULL, NULL, NULL);   /* not visible */
    wcscpy(dll, exe);
    wcscpy(wcsrchr(dll, L'\\') + 1, L"ConquerorDialog-" DIALOG_VERSION L".dll");
    HMODULE m = LoadLibraryW(dll);
    CHECK(m != NULL);
    if (m) {
        get_class = (GetClassFn)(void *)GetProcAddress(m, "DllGetClassObject");
        can_unload = (CanUnloadFn)(void *)GetProcAddress(m, "DllCanUnloadNow");
        CHECK(get_class && can_unload);
        RUN(open_many);
        RUN(save_new_file);
        RUN(two_sinks);
        RUN(quit_in_show);
        RUN(cancel_veto_close);
        RUN(fallback);
        FreeLibrary(m);
    }
    RUN(registration);
    DestroyWindow(owner);
    fx_end();
    CoUninitialize();
    return TEST_EXIT();
}
