/* fm_helper.c: ConquerorOpen.exe, the default file manager helper (docs/plans/m14-default-fm.md).
 *
 *     ConquerorOpen.exe [path]            the launcher: the shell runs it for a folder open and for Win+E
 *     ConquerorOpen.exe --set user|all    sets the default file manager (all: needs an administrator). For this
 *                                         user it also turns on the Explorer watch and the start at sign-in, as
 *                                         Settings does (setup runs this; ui_fm.c set_user does the same).
 *     ConquerorOpen.exe --undo user|all   puts the earlier values back (user: also turns off the watch)
 *     ConquerorOpen.exe --background      the background helper: the Explorer watch, the tray icon, the dialog jump, and the
 *                                         Windows dialogs of other apps (dialog_catch.c), the memory keeper of File
 *                                         Explorer (explorerkeep.h) and the messages about new drives
 *     ConquerorOpen.exe --quit            stops the background helper
 *     ConquerorOpen.exe --set-dialogs     Conqueror for the Open and Save dialogs of other apps (plat_dialogs.h)
 *     ConquerorOpen.exe --undo-dialogs    gives these dialogs back to Windows
 *
 * The exit code of --set and --undo is 0 or the Windows error. The launcher starts "Conqueror.exe --fm <target>"
 * (target: a folder, ":home" or ":pc"), or opens Explorer for the folders that Conqueror cannot show. If
 * Conqueror.exe is not next to the helper (Conqueror was removed with the setting on), the launcher undoes the
 * setting and opens Explorer.
 *
 * With CONQUEROR_FM_LOG=<file>, the helper adds one line for each action to the file: the time in ms, then the
 * action. For a caught Explorer window, it writes the time from the registration of the window to its close. */
#define COBJMACROS
#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <exdisp.h>
#include <exdispid.h>
#include <ocidl.h>
#include <servprov.h>
#include <tlhelp32.h>
#include <dbt.h>
#include <wtsapi32.h>

#include <stdarg.h>
#include <stddef.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#include "../../plat_fm.h"
#include "../../plat_dialogs.h"
#include "../../plat_explorer.h"
#include "../../plat_paths.h"
#include "../../plat_proc.h"
#include "../../../explorerkeep.h"
#include "dialog_catch.h"

/* ---- the log ---------------------------------------------------------------------------------------------- */

static ULONGLONG t0;

static void vlogf(const char *fmt, va_list ap) {
    wchar_t path[MAX_PATH];
    if (!GetEnvironmentVariableW(L"CONQUEROR_FM_LOG", path, MAX_PATH)) return;
    FILE *f = _wfopen(path, L"a");
    if (!f) return;
    fprintf(f, "%llu ", (unsigned long long)(GetTickCount64() - t0));
    vfprintf(f, fmt, ap);
    fputc('\n', f);
    fclose(f);
}
static void logf_(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vlogf(fmt, ap);
    va_end(ap);
}
void helper_log(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vlogf(fmt, ap);
    va_end(ap);
}

static void u8(char *out, int cap, const wchar_t *w) {
    if (!WideCharToMultiByte(CP_UTF8, 0, w ? w : L"", -1, out, cap, NULL, NULL)) out[0] = 0;
}

/* ---- Conqueror ---------------------------------------------------------------------------------------------- */

static wchar_t self_dir[MAX_PATH * 2];   /* the folder of the helper, with the last backslash */

static void conqueror_exe(wchar_t *out, int cap) { swprintf(out, cap, L"%lsConqueror.exe", self_dir); }

/* select: the name of an item of the folder to select in the new window (NULL or empty: none). proc: gets the process
 * (the caller closes it); NULL: not needed. */
static bool start_conqueror_proc(PlatFmTarget target, const wchar_t *path, const wchar_t *select, HANDLE *proc) {
    wchar_t exe[MAX_PATH * 2], cmd[MAX_PATH * 6];
    conqueror_exe(exe, MAX_PATH * 2);
    const wchar_t *arg = target == PLAT_FM_TO_PC ? L":pc" : target == PLAT_FM_TO_HOME ? L":home" : path;
    /* A backslash before the closing quote makes the quote a part of the argument ("E:\"), so each backslash at the
     * end of the path goes in two times. */
    size_t end = wcslen(arg);
    while (end && arg[end - 1] == L'\\') end--;
    if (select && select[0] && target == PLAT_FM_TO_FOLDER)
        swprintf(cmd, MAX_PATH * 6, L"\"%ls\" --fm \"%ls%ls\" --select \"%ls\"", exe, arg, arg + end, select);
    else
        swprintf(cmd, MAX_PATH * 6, L"\"%ls\" --fm \"%ls%ls\"", exe, arg, arg + end);
    STARTUPINFOW si = { sizeof si };
    PROCESS_INFORMATION pi;
    AllowSetForegroundWindow(ASFW_ANY);   /* the new window comes to the front, as the shell let us do */
    if (!CreateProcessW(exe, cmd, NULL, NULL, FALSE, 0, NULL, self_dir, &si, &pi)) return false;
    CloseHandle(pi.hThread);
    if (proc) *proc = pi.hProcess;
    else CloseHandle(pi.hProcess);
    char p8[MAX_PATH * 3];
    u8(p8, sizeof p8, arg);
    char s8[MAX_PATH * 3];
    u8(s8, sizeof s8, select);
    logf_("conqueror %s%s%s", p8, select && select[0] ? " select " : "", s8);
    return true;
}

static bool start_conqueror(PlatFmTarget target, const wchar_t *path, const wchar_t *select) {
    return start_conqueror_proc(target, path, select, NULL);
}

/* ---- the Explorer windows ------------------------------------------------------------------------------------ */

static const GUID SID_TopLevelBrowser = { 0x4c96be40, 0x915c, 0x11cf, { 0x99, 0xd3, 0x00, 0xaa, 0x00, 0x4a, 0xe8, 0x37 } };

/* The folder that an Explorer window (an item of IShellWindows) shows, as an absolute parsing name, and its pidl
 * (the caller frees it). False while the window has no view yet. */
static bool window_folder(IDispatch *item, wchar_t *out, int cap, PIDLIST_ABSOLUTE *pidl_out) {
    bool ok = false;
    IServiceProvider *sp = NULL;
    if (FAILED(IDispatch_QueryInterface(item, &IID_IServiceProvider, (void **)&sp))) return false;
    IShellBrowser *sb = NULL;
    if (SUCCEEDED(IServiceProvider_QueryService(sp, &SID_TopLevelBrowser, &IID_IShellBrowser, (void **)&sb))) {
        IShellView *sv = NULL;
        if (SUCCEEDED(IShellBrowser_QueryActiveShellView(sb, &sv))) {
            IFolderView *fv = NULL;
            if (SUCCEEDED(IShellView_QueryInterface(sv, &IID_IFolderView, (void **)&fv))) {
                IPersistFolder2 *pf = NULL;
                if (SUCCEEDED(IFolderView_GetFolder(fv, &IID_IPersistFolder2, (void **)&pf))) {
                    PIDLIST_ABSOLUTE pidl = NULL;
                    if (SUCCEEDED(IPersistFolder2_GetCurFolder(pf, &pidl))) {
                        PWSTR name = NULL;
                        if (SUCCEEDED(SHGetNameFromIDList(pidl, SIGDN_DESKTOPABSOLUTEPARSING, &name))) {
                            wcsncpy_s(out, (size_t)cap, name, _TRUNCATE);
                            CoTaskMemFree(name);
                            ok = true;
                        }
                        if (ok && pidl_out) *pidl_out = pidl;
                        else CoTaskMemFree(pidl);
                    }
                    IPersistFolder2_Release(pf);
                }
                IFolderView_Release(fv);
            }
            IShellView_Release(sv);
        }
        IShellBrowser_Release(sb);
    }
    IServiceProvider_Release(sp);
    return ok;
}

/* The name of the first selected item of an Explorer window (an item of IShellWindows), as a file name. Empty when
 * nothing is selected. `explorer /select,<file>` and "Show in folder" select the file after the view is up. */
static void window_selection(IDispatch *item, wchar_t *out, int cap) {
    out[0] = 0;
    IServiceProvider *sp = NULL;
    if (FAILED(IDispatch_QueryInterface(item, &IID_IServiceProvider, (void **)&sp))) return;
    IShellBrowser *sb = NULL;
    if (SUCCEEDED(IServiceProvider_QueryService(sp, &SID_TopLevelBrowser, &IID_IShellBrowser, (void **)&sb))) {
        IShellView *sv = NULL;
        if (SUCCEEDED(IShellBrowser_QueryActiveShellView(sb, &sv))) {
            IFolderView *fv = NULL;
            if (SUCCEEDED(IShellView_QueryInterface(sv, &IID_IFolderView, (void **)&fv))) {
                IShellItemArray *arr = NULL;
                if (SUCCEEDED(IFolderView_Items(fv, SVGIO_SELECTION, &IID_IShellItemArray, (void **)&arr))) {
                    DWORD n = 0;
                    IShellItem *first = NULL;
                    if (SUCCEEDED(IShellItemArray_GetCount(arr, &n)) && n > 0 &&
                        SUCCEEDED(IShellItemArray_GetItemAt(arr, 0, &first))) {
                        PWSTR name = NULL;
                        if (SUCCEEDED(IShellItem_GetDisplayName(first, SIGDN_PARENTRELATIVEPARSING, &name))) {
                            wcsncpy_s(out, (size_t)cap, name, _TRUNCATE);
                            CoTaskMemFree(name);
                        }
                        IShellItem_Release(first);
                    }
                    IShellItemArray_Release(arr);
                }
                IFolderView_Release(fv);
            }
            IShellView_Release(sv);
        }
        IShellBrowser_Release(sb);
    }
    IServiceProvider_Release(sp);
}

/* Puts a window in front of the others. This process is not the active one, so Windows refuses a plain
 * SetForegroundWindow: an empty mouse input makes us the sender of the last input, and an Alt press is the last
 * way (as plat_window_front does). */
static void force_front(HWND h) {
    INPUT none = { .type = INPUT_MOUSE };
    SendInput(1, &none, sizeof none);
    BringWindowToTop(h);
    if (SetForegroundWindow(h) && GetForegroundWindow() == h) return;
    INPUT alt[2] = { { .type = INPUT_KEYBOARD, .ki = { .wVk = VK_MENU } },
                     { .type = INPUT_KEYBOARD, .ki = { .wVk = VK_MENU, .dwFlags = KEYEVENTF_KEYUP } } };
    SendInput(1, &alt[0], sizeof alt[0]);
    SetForegroundWindow(h);
    SendInput(1, &alt[1], sizeof alt[1]);
}

void helper_front(HWND h) { force_front(h); }

/* The launcher for a path that only Explorer shows: when explorer.exe started us and one of its windows shows the
 * Control Panel or a parent of the path (a click inside that window), navigate that window. Else a new window. */
static bool launched_by_explorer(void) {
    /* A folder window can have its own explorer.exe (plat_fm_set_separate), so look at the name of the parent, not only at the shell. */
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return false;
    PROCESSENTRY32W pe = { sizeof pe };
    DWORD parent = 0, mine = 0, theirs = 0;
    for (BOOL more = Process32FirstW(snap, &pe); more; more = Process32NextW(snap, &pe))
        if (pe.th32ProcessID == GetCurrentProcessId()) { parent = pe.th32ParentProcessID; break; }
    bool hit = false;
    for (BOOL more = parent && Process32FirstW(snap, &pe); more; more = Process32NextW(snap, &pe))
        if (pe.th32ProcessID == parent) { hit = _wcsicmp(pe.szExeFile, L"explorer.exe") == 0; break; }
    CloseHandle(snap);
    return hit && ProcessIdToSessionId(GetCurrentProcessId(), &mine) && ProcessIdToSessionId(parent, &theirs) && mine == theirs;
}

static bool navigate_existing(const wchar_t *path) {
    PIDLIST_ABSOLUTE target = NULL, cpl = NULL;
    if (FAILED(SHParseDisplayName(path, NULL, &target, 0, NULL))) return false;
    SHParseDisplayName(L"::{26EE0668-A00A-44D7-9371-BEB064C98683}", NULL, &cpl, 0, NULL);
    bool done = false;
    IShellWindows *sw = NULL;
    if (SUCCEEDED(CoCreateInstance(&CLSID_ShellWindows, NULL, CLSCTX_LOCAL_SERVER, &IID_IShellWindows, (void **)&sw))) {
        long n = 0;
        IShellWindows_get_Count(sw, &n);
        for (long i = 0; i < n && !done; i++) {
            VARIANT v;
            VariantInit(&v);
            v.vt = VT_I4;
            v.lVal = i;
            IDispatch *item = NULL;
            if (FAILED(IShellWindows_Item(sw, v, &item)) || !item) continue;
            wchar_t name[MAX_PATH * 2];
            PIDLIST_ABSOLUTE cur = NULL;
            if (window_folder(item, name, MAX_PATH * 2, &cur)) {
                if (ILIsParent(cur, target, FALSE) || (cpl && ILIsEqual(cur, cpl))) {
                    IServiceProvider *sp = NULL;
                    if (SUCCEEDED(IDispatch_QueryInterface(item, &IID_IServiceProvider, (void **)&sp))) {
                        IShellBrowser *sb = NULL;
                        if (SUCCEEDED(IServiceProvider_QueryService(sp, &SID_TopLevelBrowser, &IID_IShellBrowser, (void **)&sb))) {
                            done = SUCCEEDED(IShellBrowser_BrowseObject(sb, target, SBSP_SAMEBROWSER | SBSP_ABSOLUTE));
                            IShellBrowser_Release(sb);
                        }
                        IServiceProvider_Release(sp);
                    }
                }
                CoTaskMemFree(cur);
            }
            IDispatch_Release(item);
        }
        IShellWindows_Release(sw);
    }
    CoTaskMemFree(target);
    if (cpl) CoTaskMemFree(cpl);
    return done;
}

/* ---- the shell window for "Show in folder" ----------------------------------------------------------------------
 *
 * SHOpenFolderAndSelectItems ("Show in folder" in browsers, "Open file location" and many other apps) runs the open
 * verb of the folder, and then looks in IShellWindows for a window of that folder, to call SelectItem on its view.
 * Conqueror has no such window, so the caller waited 20 s and then gave up with no selection (measured on build
 * 26300). The launcher now registers a hidden window of the folder, as the Files launcher does
 * (docs/notes/default-fm.md, section 2.1): the caller finds it at once and gives it the item. The window is an
 * IWebBrowserApp (the item of IShellWindows), an IServiceProvider and an IShellView (for SelectItem). It does not
 * give IWebBrowser2 or IShellBrowser, so code that looks for real Explorer windows (the watch) skips it.
 *
 * The launcher starts Conqueror first, so a plain folder open (a double-click) waits for nothing. Then it registers
 * the window and answers calls for SIF_GRACE_MS. The item comes about 30 ms after the registration (measured on
 * build 26300) and goes to the new Conqueror window through plat_fm_post_select. A "Show in folder" of the same
 * folder in that time also finds this window, and its item goes to the same Conqueror window. When no window takes
 * the item in SIF_TAKE_MS (the user closed it, or it shows a different folder now), the launcher starts a new
 * Conqueror window with --select. */

typedef struct SifWindow {
    IWebBrowserApp app;
    IServiceProvider sp;
    IShellView view;
    HWND hwnd;
    PIDLIST_ABSOLUTE folder[2];       /* the folder in the two forms that callers make (sif_register); [1] can be NULL */
    const wchar_t *path;              /* the folder as the shell gave it to the launcher (and to Conqueror) */
    bool done;                        /* the message loop of sif_pump stops */
    wchar_t posted[MAX_PATH * 2];     /* the item that waits for a Conqueror window (empty: none) */
    ULONGLONG posted_at;
    HANDLE proc;                      /* the Conqueror that the launcher started */
    ULONGLONG proc_at, ready_at;      /* its start, and when its window first showed (0: not yet) */
    IShellWindows *sw;
    long cookie[2], pending_cookie[2];
    bool registered[2], pending[2];
} SifWindow;

static SifWindow sif;   /* one for each launcher process; static, so AddRef and Release do not free it */
#define SIF_CLASS L"ConquerorOpenShowInFolder"
#define SIF_GRACE_MS 10000   /* the shell window stays this long after the start (as in the Files launcher) */
#define SIF_TAKE_MS 700      /* a ready Conqueror window looks for the item each 30 to 250 ms */
#define SIF_START_MS 15000   /* the longest time that the started Conqueror can need for its first frames */
#define SIF_TIMER_END 1
#define SIF_TIMER_TAKE 2
#define SIF_FROM_APP(p)  ((SifWindow *)((char *)(p) - offsetof(SifWindow, app)))
#define SIF_FROM_SP(p)   ((SifWindow *)((char *)(p) - offsetof(SifWindow, sp)))
#define SIF_FROM_VIEW(p) ((SifWindow *)((char *)(p) - offsetof(SifWindow, view)))

static HRESULT sif_qi(SifWindow *w, REFIID riid, void **out) {
    if (!out) return E_POINTER;
    *out = NULL;
    if (IsEqualIID(riid, &IID_IUnknown) || IsEqualIID(riid, &IID_IDispatch) || IsEqualIID(riid, &IID_IWebBrowser) ||
        IsEqualIID(riid, &IID_IWebBrowserApp))
        *out = &w->app;
    else if (IsEqualIID(riid, &IID_IServiceProvider))
        *out = &w->sp;
    else if (IsEqualIID(riid, &IID_IShellView) || IsEqualIID(riid, &IID_IOleWindow))
        *out = &w->view;
    else
        return E_NOINTERFACE;
    return S_OK;
}

/* IWebBrowserApp: only what a caller of IShellWindows reads. The rest says "not implemented". */
static HRESULT STDMETHODCALLTYPE app_qi(IWebBrowserApp *t, REFIID r, void **o) { return sif_qi(SIF_FROM_APP(t), r, o); }
static ULONG STDMETHODCALLTYPE app_addref(IWebBrowserApp *t) { (void)t; return 2; }
static ULONG STDMETHODCALLTYPE app_release(IWebBrowserApp *t) { (void)t; return 1; }
static HRESULT STDMETHODCALLTYPE app_tcount(IWebBrowserApp *t, UINT *n) { (void)t; if (n) *n = 0; return S_OK; }
static HRESULT STDMETHODCALLTYPE app_tinfo(IWebBrowserApp *t, UINT i, LCID l, ITypeInfo **o) {
    (void)t; (void)i; (void)l; if (o) *o = NULL; return E_NOTIMPL;
}
static HRESULT STDMETHODCALLTYPE app_ids(IWebBrowserApp *t, REFIID r, LPOLESTR *n, UINT c, LCID l, DISPID *d) {
    (void)t; (void)r; (void)n; (void)c; (void)l; (void)d; return DISP_E_UNKNOWNNAME;
}
static HRESULT STDMETHODCALLTYPE app_invoke(IWebBrowserApp *t, DISPID id, REFIID r, LCID l, WORD f, DISPPARAMS *p,
                                            VARIANT *res, EXCEPINFO *e, UINT *a) {
    (void)t; (void)id; (void)r; (void)l; (void)f; (void)p; (void)res; (void)e; (void)a; return DISP_E_MEMBERNOTFOUND;
}
static HRESULT STDMETHODCALLTYPE app_notimpl(IWebBrowserApp *t) { (void)t; return E_NOTIMPL; }
static HRESULT STDMETHODCALLTYPE app_ok(IWebBrowserApp *t) { (void)t; return S_OK; }
static HRESULT STDMETHODCALLTYPE app_quit(IWebBrowserApp *t) { PostMessageW(SIF_FROM_APP(t)->hwnd, WM_CLOSE, 0, 0); return S_OK; }
static HRESULT STDMETHODCALLTYPE app_navigate(IWebBrowserApp *t, BSTR u, VARIANT *f, VARIANT *n, VARIANT *p, VARIANT *h) {
    (void)t; (void)u; (void)f; (void)n; (void)p; (void)h; return E_NOTIMPL;
}
static HRESULT STDMETHODCALLTYPE app_refresh2(IWebBrowserApp *t, VARIANT *v) { (void)t; (void)v; return S_OK; }
static HRESULT STDMETHODCALLTYPE app_self(IWebBrowserApp *t, IDispatch **o) {
    if (!o) return E_POINTER;
    *o = (IDispatch *)t;
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE app_true(IWebBrowserApp *t, VARIANT_BOOL *b) { (void)t; if (!b) return E_POINTER; *b = VARIANT_TRUE; return S_OK; }
static HRESULT STDMETHODCALLTYPE app_false(IWebBrowserApp *t, VARIANT_BOOL *b) { (void)t; if (!b) return E_POINTER; *b = VARIANT_FALSE; return S_OK; }
static HRESULT STDMETHODCALLTYPE app_set_bool(IWebBrowserApp *t, VARIANT_BOOL b) { (void)t; (void)b; return E_NOTIMPL; }
static HRESULT bstr_out(BSTR *o, const wchar_t *s) {
    if (!o) return E_POINTER;
    *o = SysAllocString(s);
    return *o ? S_OK : E_OUTOFMEMORY;
}
static HRESULT STDMETHODCALLTYPE app_name(IWebBrowserApp *t, BSTR *o) { (void)t; return bstr_out(o, L"Conqueror"); }
static HRESULT STDMETHODCALLTYPE app_empty(IWebBrowserApp *t, BSTR *o) { (void)t; return bstr_out(o, L""); }
static HRESULT STDMETHODCALLTYPE app_set_str(IWebBrowserApp *t, BSTR s) { (void)t; (void)s; return E_NOTIMPL; }
static HRESULT STDMETHODCALLTYPE app_exe(IWebBrowserApp *t, BSTR *o) {
    (void)t;
    wchar_t exe[MAX_PATH * 2];
    conqueror_exe(exe, MAX_PATH * 2);
    return bstr_out(o, exe);
}
static HRESULT STDMETHODCALLTYPE app_zero(IWebBrowserApp *t, long *v) { (void)t; if (!v) return E_POINTER; *v = 0; return S_OK; }
static HRESULT STDMETHODCALLTYPE app_set_long(IWebBrowserApp *t, long v) { (void)t; (void)v; return E_NOTIMPL; }
static HRESULT STDMETHODCALLTYPE app_client(IWebBrowserApp *t, int *x, int *y) { (void)t; return x && y ? S_OK : E_POINTER; }
static HRESULT STDMETHODCALLTYPE app_putprop(IWebBrowserApp *t, BSTR p, VARIANT v) { (void)t; (void)p; (void)v; return E_NOTIMPL; }
static HRESULT STDMETHODCALLTYPE app_getprop(IWebBrowserApp *t, BSTR p, VARIANT *v) {
    (void)t; (void)p;
    if (!v) return E_POINTER;
    VariantInit(v);
    return E_NOTIMPL;
}
static HRESULT STDMETHODCALLTYPE app_hwnd(IWebBrowserApp *t, SHANDLE_PTR *h) {
    if (!h) return E_POINTER;
    *h = (SHANDLE_PTR)SIF_FROM_APP(t)->hwnd;
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE app_int(IWebBrowserApp *t, int *v) { (void)t; if (!v) return E_POINTER; *v = 0; return S_OK; }
static HRESULT STDMETHODCALLTYPE app_set_int(IWebBrowserApp *t, int v) { (void)t; (void)v; return E_NOTIMPL; }

static IWebBrowserAppVtbl app_vtbl = {
    .QueryInterface = app_qi, .AddRef = app_addref, .Release = app_release,
    .GetTypeInfoCount = app_tcount, .GetTypeInfo = app_tinfo, .GetIDsOfNames = app_ids, .Invoke = app_invoke,
    .GoBack = app_notimpl, .GoForward = app_notimpl, .GoHome = app_notimpl, .GoSearch = app_notimpl,
    .Navigate = app_navigate, .Refresh = app_ok, .Refresh2 = app_refresh2, .Stop = app_ok,
    .get_Application = app_self, .get_Parent = app_self, .get_Container = app_self, .get_Document = app_self,
    .get_TopLevelContainer = app_true, .get_Type = app_name,
    .get_Left = app_zero, .put_Left = app_set_long, .get_Top = app_zero, .put_Top = app_set_long,
    .get_Width = app_zero, .put_Width = app_set_long, .get_Height = app_zero, .put_Height = app_set_long,
    .get_LocationName = app_empty, .get_LocationURL = app_empty, .get_Busy = app_false, .Quit = app_quit,
    .ClientToWindow = app_client, .PutProperty = app_putprop, .GetProperty = app_getprop, .get_Name = app_name,
    .get_HWND = app_hwnd, .get_FullName = app_exe, .get_Path = app_exe,
    .get_Visible = app_false, .put_Visible = app_set_bool, .get_StatusBar = app_false, .put_StatusBar = app_set_bool,
    .get_StatusText = app_empty, .put_StatusText = app_set_str, .get_ToolBar = app_int, .put_ToolBar = app_set_int,
    .get_MenuBar = app_false, .put_MenuBar = app_set_bool, .get_FullScreen = app_false, .put_FullScreen = app_set_bool,
};

/* IServiceProvider: every service is the window itself (as in the Files launcher). */
static HRESULT STDMETHODCALLTYPE sp_qi(IServiceProvider *t, REFIID r, void **o) { return sif_qi(SIF_FROM_SP(t), r, o); }
static ULONG STDMETHODCALLTYPE sp_addref(IServiceProvider *t) { (void)t; return 2; }
static ULONG STDMETHODCALLTYPE sp_release(IServiceProvider *t) { (void)t; return 1; }
static HRESULT STDMETHODCALLTYPE sp_query(IServiceProvider *t, REFGUID sid, REFIID r, void **o) {
    (void)sid;
    return sif_qi(SIF_FROM_SP(t), r, o);
}
static IServiceProviderVtbl sp_vtbl = { sp_qi, sp_addref, sp_release, sp_query };

/* IShellView: SelectItem gives the item. */
static HRESULT STDMETHODCALLTYPE view_qi(IShellView *t, REFIID r, void **o) { return sif_qi(SIF_FROM_VIEW(t), r, o); }
static ULONG STDMETHODCALLTYPE view_addref(IShellView *t) { (void)t; return 2; }
static ULONG STDMETHODCALLTYPE view_release(IShellView *t) { (void)t; return 1; }
static HRESULT STDMETHODCALLTYPE view_window(IShellView *t, HWND *h) {
    if (!h) return E_POINTER;
    *h = SIF_FROM_VIEW(t)->hwnd;
    return *h ? S_OK : E_FAIL;
}
static HRESULT STDMETHODCALLTYPE view_help(IShellView *t, BOOL b) { (void)t; (void)b; return E_NOTIMPL; }
static HRESULT STDMETHODCALLTYPE view_accel(IShellView *t, MSG *m) { (void)t; (void)m; return S_FALSE; }
static HRESULT STDMETHODCALLTYPE view_modeless(IShellView *t, BOOL b) { (void)t; (void)b; return S_OK; }
static HRESULT STDMETHODCALLTYPE view_activate(IShellView *t, UINT u) { (void)t; (void)u; return S_OK; }
static HRESULT STDMETHODCALLTYPE view_refresh(IShellView *t) { (void)t; return S_OK; }
static HRESULT STDMETHODCALLTYPE view_create(IShellView *t, IShellView *prev, LPCFOLDERSETTINGS fs, IShellBrowser *sb,
                                             RECT *rc, HWND *h) {
    (void)t; (void)prev; (void)fs; (void)sb; (void)rc;
    if (h) *h = NULL;
    return E_NOTIMPL;
}
static HRESULT STDMETHODCALLTYPE view_destroy(IShellView *t) { (void)t; return S_OK; }
static HRESULT STDMETHODCALLTYPE view_info(IShellView *t, LPFOLDERSETTINGS fs) {
    (void)t;
    if (!fs) return E_POINTER;
    memset(fs, 0, sizeof *fs);
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE view_pages(IShellView *t, DWORD r, LPFNSVADDPROPSHEETPAGE f, LPARAM l) {
    (void)t; (void)r; (void)f; (void)l; return E_NOTIMPL;
}
static HRESULT STDMETHODCALLTYPE view_save(IShellView *t) { (void)t; return S_OK; }
static HRESULT STDMETHODCALLTYPE view_select(IShellView *t, PCUITEMID_CHILD item, SVSIF flags) {
    SifWindow *w = SIF_FROM_VIEW(t);
    /* The first item of a call comes with SVSI_FOCUSED (and SVSI_DESELECTOTHERS); the other items have SVSI_SELECT
     * only. Conqueror selects one item: the first. */
    bool first = (flags & (SVSI_FOCUSED | SVSI_DESELECTOTHERS)) != 0;
    if (!item || !first) return S_OK;
    PIDLIST_ABSOLUTE full = ILCombine(w->folder[0], item);   /* a child item: the same name with either form */
    if (!full) return E_OUTOFMEMORY;
    PWSTR name = NULL;
    if (SUCCEEDED(SHGetNameFromIDList(full, SIGDN_DESKTOPABSOLUTEPARSING, &name))) {
        const wchar_t *leaf = wcsrchr(name, L'\\');
        leaf = leaf ? leaf + 1 : name;
        char n8[MAX_PATH * 3];
        u8(n8, sizeof n8, leaf);
        AllowSetForegroundWindow(ASFW_ANY);   /* the Conqueror window that takes it comes to the front */
        plat_fm_post_select(w->path, leaf);   /* the Conqueror window of the folder takes it (sif_check_taken) */
        wcsncpy_s(w->posted, MAX_PATH * 2, leaf, _TRUNCATE);
        w->posted_at = GetTickCount64();
        SetTimer(w->hwnd, SIF_TIMER_TAKE, 50, NULL);
        logf_("show in folder: %s", n8);
        CoTaskMemFree(name);
    } else logf_("show in folder: no name for the item");
    CoTaskMemFree(full);
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE view_object(IShellView *t, UINT u, REFIID r, void **o) {
    (void)t; (void)u; (void)r;
    if (o) *o = NULL;
    return E_NOINTERFACE;
}
static IShellViewVtbl view_vtbl = {
    .QueryInterface = view_qi, .AddRef = view_addref, .Release = view_release, .GetWindow = view_window,
    .ContextSensitiveHelp = view_help, .TranslateAccelerator = view_accel, .EnableModeless = view_modeless,
    .UIActivate = view_activate, .Refresh = view_refresh, .CreateViewWindow = view_create,
    .DestroyViewWindow = view_destroy, .GetCurrentInfo = view_info, .AddPropertySheetPages = view_pages,
    .SaveViewState = view_save, .SelectItem = view_select, .GetItemObject = view_object,
};

static BOOL CALLBACK visible_of(HWND h, LPARAM lp) {
    DWORD pid = 0, *want = (DWORD *)lp;
    GetWindowThreadProcessId(h, &pid);
    if (pid != *want || !IsWindowVisible(h)) return TRUE;
    *want = 0;
    return FALSE;
}

/* True when the process ended, or shows a window. Conqueror shows its window after the first frames, and from the
 * first frame it looks for the item (ui_fm.c). WaitForInputIdle can be true before that. */
static bool proc_ready(HANDLE proc) {
    if (WaitForSingleObject(proc, 0) == WAIT_OBJECT_0) return true;
    DWORD pid = GetProcessId(proc);
    EnumWindows(visible_of, (LPARAM)&pid);
    return pid == 0;
}

/* A posted item that no Conqueror window took in SIF_TAKE_MS: a new window shows it. The time counts from when the
 * started Conqueror is ready, because the first item often comes before its first frame. */
static void sif_check_taken(void) {
    if (!sif.posted[0]) { KillTimer(sif.hwnd, SIF_TIMER_TAKE); return; }
    bool taken = plat_fm_select_taken();
    ULONGLONG now = GetTickCount64(), from = sif.posted_at;
    if (!taken && sif.proc) {
        if (!sif.ready_at && !proc_ready(sif.proc) && now - sif.proc_at < SIF_START_MS) return;   /* still starting */
        if (!sif.ready_at) sif.ready_at = now;
        if (sif.ready_at > from) from = sif.ready_at;
    }
    if (!taken && now - from < SIF_TAKE_MS) return;
    KillTimer(sif.hwnd, SIF_TIMER_TAKE);
    if (!taken) {
        char n8[MAX_PATH * 3];
        u8(n8, sizeof n8, sif.posted);
        logf_("show in folder: no window took %s", n8);
        start_conqueror(PLAT_FM_TO_FOLDER, sif.path, sif.posted);
    }
    sif.posted[0] = 0;
}

/* The hidden window: its end timer and a Quit end the message loop of sif_pump. */
static LRESULT CALLBACK sif_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_TIMER && wp == SIF_TIMER_TAKE) { sif_check_taken(); return 0; }
    if (msg == WM_TIMER || msg == WM_CLOSE) { sif.done = true; return 0; }
    return DefWindowProcW(h, msg, wp, lp);
}

/* Answers the calls to the window (they come as messages) until a Quit, or for ms. */
static void sif_pump(int ms) {
    sif.done = false;
    SetTimer(sif.hwnd, SIF_TIMER_END, (UINT)ms, NULL);
    MSG m;
    while ((!sif.done || sif.posted[0]) && GetMessageW(&m, NULL, 0, 0) > 0) {   /* a posted item is seen to its end */
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }
    KillTimer(sif.hwnd, SIF_TIMER_END);
}

/* A pidl as the VARIANT that IShellWindows takes (an array of bytes). The caller clears it. */
static bool pidl_variant(PCIDLIST_ABSOLUTE pidl, VARIANT *v) {
    VariantInit(v);
    UINT size = ILGetSize(pidl);
    SAFEARRAY *a = SafeArrayCreateVector(VT_UI1, 0, size);
    if (!a) return false;
    void *data = NULL;
    if (FAILED(SafeArrayAccessData(a, &data))) { SafeArrayDestroy(a); return false; }
    memcpy(data, pidl, size);
    SafeArrayUnaccessData(a);
    v->vt = VT_ARRAY | VT_UI1;
    v->parray = a;
    return true;
}

/* Registers the window for one form of the folder (sif.folder[i]): a pending registration, the window, then a
 * navigation to the folder. */
static HRESULT sif_register_form(int i) {
    VARIANT where, empty;
    VariantInit(&empty);
    if (!pidl_variant(sif.folder[i], &where)) return E_OUTOFMEMORY;
    HRESULT hr = IShellWindows_RegisterPending(sif.sw, (long)GetCurrentThreadId(), &where, &empty, SWC_BROWSER,
                                               &sif.pending_cookie[i]);
    sif.pending[i] = SUCCEEDED(hr);
    if (SUCCEEDED(hr)) {
        hr = IShellWindows_Register(sif.sw, (IDispatch *)&sif.app, (long)(LONG_PTR)sif.hwnd, SWC_BROWSER, &sif.cookie[i]);
        sif.registered[i] = SUCCEEDED(hr);
    }
    if (SUCCEEDED(hr)) hr = IShellWindows_OnNavigate(sif.sw, sif.cookie[i], &where);
    VariantClear(&where);
    return hr;
}

/* Registers the hidden window of the folder in IShellWindows. False when that fails (the launcher then only starts
 * Conqueror, as before).
 * SHOpenFolderAndSelectItems looks for a window of exactly the folder item that the caller made (ILIsEqual), and
 * callers make it in two forms. SHParseDisplayName gives a known folder as one item ("Downloads"). The desktop's
 * IShellFolder::ParseDisplayName (Chromium, so Brave, Chrome, Edge and Electron apps) gives the full path
 * ("This PC\C:\Users\...\Downloads"), and a longer item for other folders under the user folder too. The window
 * registers each form that is different. */
static bool sif_register(const wchar_t *path) {
    sif.app.lpVtbl = &app_vtbl;
    sif.sp.lpVtbl = &sp_vtbl;
    sif.view.lpVtbl = &view_vtbl;
    sif.path = path;
    if (FAILED(SHParseDisplayName(path, NULL, &sif.folder[0], 0, NULL))) return false;
    wchar_t slash[MAX_PATH * 2 + 2];
    size_t n = wcslen(path);
    swprintf(slash, MAX_PATH * 2 + 2, n && path[n - 1] == L'\\' ? L"%ls" : L"%ls\\", path);   /* as Chromium */
    IShellFolder *desktop = NULL;
    if (SUCCEEDED(SHGetDesktopFolder(&desktop))) {
        PIDLIST_RELATIVE other = NULL;
        if (SUCCEEDED(IShellFolder_ParseDisplayName(desktop, NULL, NULL, slash, NULL, &other, NULL)) && other) {
            if (ILIsEqual(sif.folder[0], (PCIDLIST_ABSOLUTE)other)) CoTaskMemFree(other);
            else sif.folder[1] = (PIDLIST_ABSOLUTE)other;
        }
        IShellFolder_Release(desktop);
    }
    if (FAILED(CoCreateInstance(&CLSID_ShellWindows, NULL, CLSCTX_LOCAL_SERVER, &IID_IShellWindows, (void **)&sif.sw)))
        return false;
    WNDCLASSW wc = { 0 };
    wc.lpfnWndProc = sif_proc;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.lpszClassName = SIF_CLASS;
    RegisterClassW(&wc);
    sif.hwnd = CreateWindowExW(WS_EX_TOOLWINDOW, SIF_CLASS, L"", WS_POPUP, 0, 0, 0, 0, NULL, NULL, wc.hInstance, NULL);
    if (!sif.hwnd) return false;
    bool any = false;
    for (int i = 0; i < 2; i++) {
        if (!sif.folder[i]) continue;
        HRESULT hr = sif_register_form(i);
        if (FAILED(hr)) logf_("show in folder: no shell window for form %d (%08lx)", i, (unsigned long)hr);
        else any = true;
    }
    logf_("show in folder: registered %s", sif.folder[1] ? "two forms" : "one form");
    return any;
}

static void sif_end(void) {
    if (sif.sw) {
        for (int i = 0; i < 2; i++) {
            if (sif.registered[i]) IShellWindows_Revoke(sif.sw, sif.cookie[i]);
            if (sif.pending[i] && sif.pending_cookie[i] != sif.cookie[i]) IShellWindows_Revoke(sif.sw, sif.pending_cookie[i]);
            sif.registered[i] = sif.pending[i] = false;
        }
        IShellWindows_Release(sif.sw);
        sif.sw = NULL;
    }
    if (sif.hwnd) { DestroyWindow(sif.hwnd); sif.hwnd = NULL; }
    for (int i = 0; i < 2; i++) { CoTaskMemFree(sif.folder[i]); sif.folder[i] = NULL; }
    if (sif.proc) { CloseHandle(sif.proc); sif.proc = NULL; }
}

static int launcher(const wchar_t *path) {
    wchar_t exe[MAX_PATH * 2];
    conqueror_exe(exe, MAX_PATH * 2);
    if (GetFileAttributesW(exe) == INVALID_FILE_ATTRIBUTES) {   /* Conqueror is gone: give the folders back */
        plat_fm_undo(PLAT_FM_USER);
        plat_fm_undo(PLAT_FM_ALL);   /* works only with an administrator; the user keys win for this user anyway */
        plat_fm_set_autostart(false);
        plat_fm_set_separate(false);
        logf_("no Conqueror.exe: undo");
        plat_fm_open_in_explorer(path && path[0] ? path : L"::{20D04FE0-3AEA-1069-A2D8-08002B30309D}");
        return 0;
    }
    PlatFmTarget t = plat_fm_classify(path);
    char p8[MAX_PATH * 3];
    u8(p8, sizeof p8, path);
    if (t == PLAT_FM_TO_EXPLORER) {
        if (launched_by_explorer() && navigate_existing(path)) { logf_("navigate %s", p8); return 0; }
        logf_("explorer %s", p8);
        return plat_fm_open_in_explorer(path) ? 0 : 1;
    }
    if (start_conqueror_proc(t, path, NULL, &sif.proc)) {
        /* A folder: the shell window for "Show in folder" (see above). */
        sif.proc_at = GetTickCount64();
        if (t == PLAT_FM_TO_FOLDER && sif_register(path)) sif_pump(SIF_GRACE_MS);
        sif_end();
        return 0;
    }
    logf_("Conqueror did not start: explorer %s", p8);
    return plat_fm_open_in_explorer(path) ? 0 : 1;
}

/* ---- the background helper ------------------------------------------------------------------------------------ */

#define BG_CLASS L"ConquerorOpenBackground"
#define WM_BG_REFRESH (WM_APP + 1)
#define WM_BG_TRAY    (WM_APP + 2)
#define TIMER_WATCH   1
#define TIMER_CONNECT 2   /* the watch looks for the new Explorer after a restart */
#define WM_BG_JUMP    (WM_APP + 3)
#define WM_BG_SHELL   (WM_APP + 4)   /* the Explorer process of the taskbar ended */
#define TIMER_KEEP    3   /* the memory keeper: one check each 10 minutes */
#define WM_BG_KEEP    (WM_APP + 5)   /* a check ended: wParam KeepMsg, lParam a text that the window frees */
#define WM_BG_TOAST   (WM_APP + 6)   /* the user did something with a notification */
#define WM_BG_DRIVE   (WM_APP + 7)   /* a new drive is ready: wParam its letter, lParam its name (the window frees it) */
#define MAX_SEEN      256

static HWND bg_wnd;
static UINT taskbar_created;
static bool opt_watch, opt_tray, opt_jump, opt_dialogs, tray_shown;
static HHOOK jump_hook;
static IShellWindows *shell_windows;
static IConnectionPoint *cp;
static DWORD cp_cookie;
static int connect_tries;
static HANDLE shell_proc, shell_wait;   /* the Explorer process of the taskbar, and the wait for its end */

/* The Explorer windows: the ones we already know (seen), and the new ones that we hid until we know their folder. */
static HWND seen[MAX_SEEN];
static int seen_n;
typedef struct Pending {
    HWND h;
    ULONGLONG at;          /* when we first saw the window */
    ULONGLONG folder_at;   /* when its folder was first known (0: not yet) */
    bool hidden;
    bool touched;          /* the window was in IShellWindows in this scan */
} Pending;
#define SELECT_WAIT_MS 300   /* a window of a folder gets this time to show its selection (`explorer /select,`) */
#define HIDE_GIVE_UP_MS 3000
static Pending pending[16];
static int pending_n;
static ULONGLONG registered_at;   /* the last WindowRegistered event */

static bool is_seen(HWND h) {
    for (int i = 0; i < seen_n; i++) if (seen[i] == h) return true;
    return false;
}
static void add_seen(HWND h) {
    if (is_seen(h)) return;
    if (seen_n == MAX_SEEN) { memmove(seen, seen + 1, sizeof seen[0] * (MAX_SEEN - 1)); seen_n--; }
    seen[seen_n++] = h;
}
static void forget_dead(void) {
    int j = 0;
    for (int i = 0; i < seen_n; i++) if (IsWindow(seen[i])) seen[j++] = seen[i];
    seen_n = j;
}

static Pending *pending_find(HWND h) {
    for (int k = 0; k < pending_n; k++) if (pending[k].h == h) return &pending[k];
    return NULL;
}

/* The new window waits in the list, hidden, until we know its folder. at: when the window appeared. */
static Pending *pending_add(HWND h, ULONGLONG at) {
    if (pending_n == (int)(sizeof pending / sizeof pending[0])) return NULL;
    Pending *p = &pending[pending_n++];
    memset(p, 0, sizeof *p);
    p->h = h;
    p->at = at;
    p->hidden = IsWindowVisible(h) != 0;
    if (p->hidden) ShowWindow(h, SW_HIDE);   /* no flash while we read its folder */
    return p;
}

static void pending_drop(Pending *p) { *p = pending[--pending_n]; }

/* Gives a window back to File Explorer. */
static void give_back(Pending *p) {
    if (p->hidden && IsWindow(p->h)) { ShowWindow(p->h, SW_SHOW); force_front(p->h); }
}

/* Looks at all Explorer windows. first: at the start, only notes them. Returns true while a new window waits for
 * its view or its selection (then the timer runs again). */
static bool scan_windows(bool first) {
    if (!shell_windows) return false;
    bool waiting = false;
    long n = 0;
    IShellWindows_get_Count(shell_windows, &n);
    for (long i = 0; i < n; i++) {
        VARIANT v;
        VariantInit(&v);
        v.vt = VT_I4;
        v.lVal = i;
        IDispatch *item = NULL;
        if (FAILED(IShellWindows_Item(shell_windows, v, &item)) || !item) continue;
        IWebBrowser2 *wb = NULL;
        if (FAILED(IDispatch_QueryInterface(item, &IID_IWebBrowser2, (void **)&wb))) { IDispatch_Release(item); continue; }
        SHANDLE_PTR hp = 0;
        IWebBrowser2_get_HWND(wb, &hp);
        HWND h = (HWND)hp;
        if (!h || is_seen(h)) { IWebBrowser2_Release(wb); IDispatch_Release(item); continue; }
        if (first) { add_seen(h); IWebBrowser2_Release(wb); IDispatch_Release(item); continue; }
        Pending *p = pending_find(h);
        if (!p) {
            p = pending_add(h, registered_at ? registered_at : GetTickCount64());
            if (p) logf_("window %p found after %llu ms", (void *)h, (unsigned long long)(GetTickCount64() - p->at));
        }
        if (p) p->touched = true;
        wchar_t name[MAX_PATH * 2], sel[MAX_PATH * 2] = L"";
        if (window_folder(item, name, MAX_PATH * 2, NULL)) {
            PlatFmTarget t = plat_fm_classify(name);
            char n8[MAX_PATH * 3];
            u8(n8, sizeof n8, name);
            bool take = t != PLAT_FM_TO_EXPLORER && !plat_fm_explorer_marked(name);
            bool wait_for_selection = false;
            if (take && t == PLAT_FM_TO_FOLDER) {
                /* The caller of `explorer /select,<file>` selects the file after the view is up: give it a short
                 * time. Home and This PC (Win+E) never have a selection. */
                window_selection(item, sel, MAX_PATH * 2);
                if (!sel[0] && p) {
                    ULONGLONG now = GetTickCount64();
                    if (!p->folder_at) p->folder_at = now;
                    wait_for_selection = now - p->folder_at < SELECT_WAIT_MS;
                }
            }
            if (wait_for_selection) {
                waiting = true;
            } else {
                add_seen(h);
                if (take && start_conqueror(t, name, sel)) {
                    IWebBrowser2_Quit(wb);
                    logf_("caught %s: closed %llu ms after the registration", n8,
                          (unsigned long long)(GetTickCount64() - (p ? p->at : GetTickCount64())));
                } else {
                    if (p) give_back(p);
                    logf_("left %s", n8);
                }
                if (p) pending_drop(p);
            }
        } else if (p && GetTickCount64() - p->at > HIDE_GIVE_UP_MS) {   /* no view after 3 s: give the window back */
            add_seen(h);
            give_back(p);
            logf_("window %p: no folder after 3 s", (void *)h);
            pending_drop(p);
        } else waiting = true;
        IWebBrowser2_Release(wb);
        IDispatch_Release(item);
    }
    /* A window that the hook hid, but that IShellWindows does not list: give it back after a while. */
    for (int k = pending_n - 1; k >= 0; k--) {
        Pending *q = &pending[k];
        if (q->touched) { q->touched = false; continue; }
        if (!IsWindow(q->h)) { pending_drop(q); continue; }
        if (GetTickCount64() - q->at > HIDE_GIVE_UP_MS) {
            add_seen(q->h);
            give_back(q);
            logf_("window %p: not registered after 3 s", (void *)q->h);
            pending_drop(q);
        } else waiting = true;
    }
    return waiting;
}

/* The moment that a new Explorer window becomes visible. The hook hides it at once, so the user does not see a File
 * Explorer window that is about to close. The scan then decides: Conqueror takes the folder, or the window comes
 * back. Explorer usually registers the window in IShellWindows before it shows it, so the scan often knows the
 * window already; for a window that it does not know yet, the hook adds it. */
static HWINEVENTHOOK show_hook;
static void CALLBACK on_show(HWINEVENTHOOK hook, DWORD event, HWND h, LONG obj, LONG child, DWORD thread, DWORD time) {
    (void)hook; (void)event; (void)thread; (void)time;
    if (obj != OBJID_WINDOW || child != CHILDID_SELF || !h || !opt_watch || !shell_windows) return;
    wchar_t cls[32];
    if (GetAncestor(h, GA_ROOT) != h || !GetClassNameW(h, cls, 32) || wcscmp(cls, L"CabinetWClass") != 0) return;
    logf_("show event %p (seen %d)", (void *)h, is_seen(h));
    if (is_seen(h)) return;
    if (plat_fm_explorer_recent()) { add_seen(h); return; }   /* Conqueror opened this window on purpose */
    Pending *p = pending_find(h);
    if (!p) {
        p = pending_add(h, GetTickCount64());
        logf_("window %p shown: hidden at once", (void *)h);
    } else if (IsWindowVisible(h)) {
        /* Explorer registers a new window first and shows it about 15 ms later (measured on build 26300), so the
         * scan usually finds it before this event. Hide it now, and show it again if it goes back to Explorer. */
        ShowWindow(h, SW_HIDE);
        p->hidden = true;
        logf_("window %p shown while it waits: hidden", (void *)h);
    }
    SetTimer(bg_wnd, TIMER_WATCH, 1, NULL);
}

/* The sink of DShellWindowsEvents: an IDispatch that only reads WindowRegistered. */
static HRESULT STDMETHODCALLTYPE sink_qi(IDispatch *self, REFIID riid, void **out) {
    if (IsEqualIID(riid, &IID_IUnknown) || IsEqualIID(riid, &IID_IDispatch) || IsEqualIID(riid, &DIID_DShellWindowsEvents)) {
        *out = self;
        return S_OK;
    }
    *out = NULL;
    return E_NOINTERFACE;
}
static ULONG STDMETHODCALLTYPE sink_addref(IDispatch *self) { (void)self; return 2; }
static ULONG STDMETHODCALLTYPE sink_release(IDispatch *self) { (void)self; return 1; }
static HRESULT STDMETHODCALLTYPE sink_count(IDispatch *self, UINT *n) { (void)self; *n = 0; return S_OK; }
static HRESULT STDMETHODCALLTYPE sink_typeinfo(IDispatch *self, UINT i, LCID l, ITypeInfo **t) {
    (void)self; (void)i; (void)l; *t = NULL; return E_NOTIMPL;
}
static HRESULT STDMETHODCALLTYPE sink_ids(IDispatch *self, REFIID r, LPOLESTR *names, UINT n, LCID l, DISPID *ids) {
    (void)self; (void)r; (void)names; (void)n; (void)l; (void)ids; return E_NOTIMPL;
}
static HRESULT STDMETHODCALLTYPE sink_invoke(IDispatch *self, DISPID id, REFIID r, LCID l, WORD f, DISPPARAMS *p,
                                             VARIANT *res, EXCEPINFO *e, UINT *a) {
    (void)self; (void)r; (void)l; (void)f; (void)p; (void)res; (void)e; (void)a;
    if (id == DISPID_WINDOWREGISTERED && opt_watch) {
        registered_at = GetTickCount64();
        SetTimer(bg_wnd, TIMER_WATCH, 1, NULL);   /* read the window outside of the event */
    } else if (id == DISPID_WINDOWREVOKED) forget_dead();
    return S_OK;
}
static IDispatchVtbl sink_vtbl = { sink_qi, sink_addref, sink_release, sink_count, sink_typeinfo, sink_ids, sink_invoke };
static IDispatch sink = { &sink_vtbl };

static void watch_start(void) {
    if (shell_windows) return;
    if (FAILED(CoCreateInstance(&CLSID_ShellWindows, NULL, CLSCTX_LOCAL_SERVER, &IID_IShellWindows, (void **)&shell_windows))) {
        logf_("no ShellWindows");
        return;
    }
    IConnectionPointContainer *cpc = NULL;
    if (SUCCEEDED(IShellWindows_QueryInterface(shell_windows, &IID_IConnectionPointContainer, (void **)&cpc))) {
        if (SUCCEEDED(IConnectionPointContainer_FindConnectionPoint(cpc, &DIID_DShellWindowsEvents, &cp)))
            if (FAILED(IConnectionPoint_Advise(cp, (IUnknown *)&sink, &cp_cookie))) { IConnectionPoint_Release(cp); cp = NULL; }
        IConnectionPointContainer_Release(cpc);
    }
    scan_windows(true);
    show_hook = SetWinEventHook(EVENT_OBJECT_SHOW, EVENT_OBJECT_SHOW, NULL, on_show, 0, 0,
                                WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
    logf_("watch on (%d windows, show hook %d)", seen_n, show_hook != NULL);
}

static void watch_stop(void) {
    if (show_hook) { UnhookWinEvent(show_hook); show_hook = NULL; }
    if (cp) { IConnectionPoint_Unadvise(cp, cp_cookie); IConnectionPoint_Release(cp); cp = NULL; }
    if (shell_windows) { IShellWindows_Release(shell_windows); shell_windows = NULL; }
    for (int i = 0; i < pending_n; i++) give_back(&pending[i]);
    pending_n = 0;
    seen_n = 0;
}

/* The dialog jump: the Open or Save dialog that has the focus goes to the last folder of Conqueror. It types the
 * folder into the file name box, presses OK (a folder in that box makes the dialog go there), and puts the old text
 * back. */
static HWND find_name_box(HWND dlg) {
    HWND combo = GetDlgItem(dlg, 0x47C);   /* cmb13: the file name combo box of the common dialogs */
    if (combo) {
        HWND edit = FindWindowExW(combo, NULL, L"ComboBox", NULL);
        HWND e2 = FindWindowExW(edit ? edit : combo, NULL, L"Edit", NULL);
        if (e2) return e2;
    }
    return GetDlgItem(dlg, 0x480);         /* edt1: the old dialogs */
}

/* The Open or Save dialog that has the focus, or NULL. */
static HWND file_dialog(void) {
    HWND dlg = GetForegroundWindow();
    wchar_t cls[64];
    if (!dlg || !GetClassNameW(dlg, cls, 64) || wcscmp(cls, L"#32770") != 0) return NULL;
    return find_name_box(dlg) ? dlg : NULL;
}

/* Ctrl+G (no Alt, no Shift, no Win) while an Open or Save dialog has the focus. The key does nothing in these
 * dialogs, so the hook takes it. In all other windows the key goes on as usual. */
static LRESULT CALLBACK jump_key(int code, WPARAM wp, LPARAM lp) {
    if (code == HC_ACTION && (wp == WM_KEYDOWN || wp == WM_SYSKEYDOWN)) {
        const KBDLLHOOKSTRUCT *k = (const KBDLLHOOKSTRUCT *)lp;
        if (k->vkCode == 'G' && GetAsyncKeyState(VK_CONTROL) < 0 && GetAsyncKeyState(VK_MENU) >= 0 &&
            GetAsyncKeyState(VK_SHIFT) >= 0 && GetAsyncKeyState(VK_LWIN) >= 0 && GetAsyncKeyState(VK_RWIN) >= 0 && file_dialog()) {
            PostMessageW(bg_wnd, WM_BG_JUMP, 0, 0);   /* not in the hook: the hook must return at once */
            return 1;
        }
    }
    return CallNextHookEx(jump_hook, code, wp, lp);
}

static void dialog_jump(void) {
    HWND dlg = file_dialog();
    if (!dlg) { logf_("jump: no dialog"); return; }
    HWND box = find_name_box(dlg);
    wchar_t folder[1024];
    if (!box || !plat_fm_last_folder(folder, 1024)) { logf_("jump: no box or no folder"); return; }
    wchar_t old[1024] = L"";
    SendMessageW(box, WM_GETTEXT, 1024, (LPARAM)old);
    SendMessageW(box, WM_SETTEXT, 0, (LPARAM)folder);
    SendMessageW(dlg, WM_COMMAND, MAKEWPARAM(IDOK, BN_CLICKED), (LPARAM)GetDlgItem(dlg, IDOK));
    SendMessageW(box, WM_SETTEXT, 0, (LPARAM)old);
    char f8[3200];
    u8(f8, sizeof f8, folder);
    logf_("jump %s", f8);
}

/* The tray icon. */
static void tray(bool show) {
    NOTIFYICONDATAW nid = { sizeof nid };
    nid.hWnd = bg_wnd;
    nid.uID = 1;
    if (!show) {
        if (tray_shown) Shell_NotifyIconW(NIM_DELETE, &nid);
        tray_shown = false;
        return;
    }
    wchar_t exe[MAX_PATH * 2];
    conqueror_exe(exe, MAX_PATH * 2);
    HICON icon = NULL;
    ExtractIconExW(exe, 0, NULL, &icon, 1);
    nid.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
    nid.uCallbackMessage = WM_BG_TRAY;
    nid.hIcon = icon ? icon : LoadIconW(NULL, (LPCWSTR)IDI_APPLICATION);
    wcscpy_s(nid.szTip, 128, L"Conqueror");
    tray_shown = (tray_shown && Shell_NotifyIconW(NIM_MODIFY, &nid)) || Shell_NotifyIconW(NIM_ADD, &nid);   /* a new Explorer has no icon */
    if (icon) DestroyIcon(icon);
    logf_("tray icon: %d", tray_shown);
}

/* The end of the Explorer process of the taskbar. The message TaskbarCreated is not sufficient: it did not come in a real restart
 * on build 26300 (docs/plans/m26-explorer-relief.md). The wait uses no CPU time. */
static void CALLBACK shell_ended(void *ctx, BOOLEAN timeout) {
    (void)ctx; (void)timeout;
    PostMessageW(bg_wnd, WM_BG_SHELL, 0, 0);   /* another thread: only tell the window */
}

static void shell_unfollow(void) {
    if (shell_wait) { UnregisterWaitEx(shell_wait, INVALID_HANDLE_VALUE); shell_wait = NULL; }
    if (shell_proc) { CloseHandle(shell_proc); shell_proc = NULL; }
}

/* False when there is no taskbar process now. */
static bool shell_follow(void) {
    if (shell_wait) return true;
    DWORD pid = 0;
    HWND w = GetShellWindow();
    if (w) GetWindowThreadProcessId(w, &pid);
    shell_proc = pid ? OpenProcess(SYNCHRONIZE, FALSE, pid) : NULL;
    if (shell_proc && RegisterWaitForSingleObject(&shell_wait, shell_proc, shell_ended, NULL, INFINITE, WT_EXECUTEONLYONCE)) return true;
    shell_wait = NULL;
    shell_unfollow();
    return false;
}

/* Connects to the new Explorer. The window list and its events belong to the old process. The new one can need a moment before it
 * answers: try each second, and after 30 times each 5 seconds. */
static void shell_again(void) {
    bool ok = shell_follow();
    if (ok && opt_watch) {
        watch_stop();
        watch_start();
        ok = shell_windows && cp;
    }
    if (!ok) { SetTimer(bg_wnd, TIMER_CONNECT, ++connect_tries < 30 ? 1000 : 5000, NULL); return; }
    KillTimer(bg_wnd, TIMER_CONNECT);
    if (opt_tray) tray(true);
    logf_("connected to the new Explorer after %d more tries", connect_tries);
}

static void tray_menu(void) {
    HMENU m = CreatePopupMenu();
    AppendMenuW(m, MF_STRING, 1, L"New window");
    AppendMenuW(m, MF_SEPARATOR, 0, NULL);
    AppendMenuW(m, MF_STRING, 2, L"Exit");
    POINT pt;
    GetCursorPos(&pt);
    SetForegroundWindow(bg_wnd);
    int cmd = TrackPopupMenu(m, TPM_RETURNCMD | TPM_RIGHTBUTTON, pt.x, pt.y, 0, bg_wnd, NULL);
    DestroyMenu(m);
    if (cmd == 1) start_conqueror(PLAT_FM_TO_HOME, NULL, NULL);
    else if (cmd == 2) DestroyWindow(bg_wnd);
}

/* ---- a notification -------------------------------------------------------------------------------------------- */

/* It needs an icon in the notification area. The icon is there only while the notification is. */
static enum { TOAST_NONE, TOAST_RESTART, TOAST_TELL, TOAST_DRIVE } toast_kind;
static wchar_t toast_drive;

static void toast_end(void) {
    if (!toast_kind) return;
    NOTIFYICONDATAW nid = { .cbSize = sizeof nid, .hWnd = bg_wnd, .uID = 2 };
    Shell_NotifyIconW(NIM_DELETE, &nid);
    toast_kind = TOAST_NONE;
}

static void toast(int kind, const wchar_t *title, const wchar_t *body) {
    toast_end();
    wchar_t exe[MAX_PATH * 2];
    conqueror_exe(exe, MAX_PATH * 2);
    HICON icon = NULL;
    ExtractIconExW(exe, 0, NULL, &icon, 1);
    NOTIFYICONDATAW nid = { .cbSize = sizeof nid, .hWnd = bg_wnd, .uID = 2 };
    nid.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP | NIF_INFO;
    nid.uCallbackMessage = WM_BG_TOAST;
    nid.hIcon = icon ? icon : LoadIconW(NULL, (LPCWSTR)IDI_APPLICATION);
    nid.dwInfoFlags = NIIF_USER | NIIF_NOSOUND | NIIF_RESPECT_QUIET_TIME;
    wcscpy_s(nid.szTip, 128, L"Conqueror");
    wcsncpy_s(nid.szInfoTitle, 64, title, _TRUNCATE);
    wcsncpy_s(nid.szInfo, 256, body, _TRUNCATE);
    if (Shell_NotifyIconW(NIM_ADD, &nid)) toast_kind = kind;
    if (icon) DestroyIcon(icon);
    logf_("notification %d: %d", kind, toast_kind);
}

/* ---- the memory keeper of File Explorer (docs/plans/m26-explorer-relief.md, 5.2) --------------------------------- */

typedef enum KeepMsg { KEEP_MSG_ASK, KEEP_MSG_TELL } KeepMsg;
typedef enum KeepWork { KEEP_WORK_CHECK, KEEP_WORK_AWAY, KEEP_WORK_CLICK } KeepWork;
static volatile LONG keep_works;          /* one check at a time */
static volatile LONG pc_locked, display_off;
static HPOWERNOTIFY display_note;
static bool keep_on;

static int64_t unix_now(void) {
    FILETIME f;
    GetSystemTimeAsFileTime(&f);
    return (int64_t)(((uint64_t)f.dwHighDateTime << 32 | f.dwLowDateTime) / 10000000) - 11644473600LL;
}

static void keep_post(KeepMsg what, const char *text) {
    int n = MultiByteToWideChar(CP_UTF8, 0, text, -1, NULL, 0);
    wchar_t *w = n > 0 ? malloc((size_t)n * sizeof *w) : NULL;
    if (!w) return;
    MultiByteToWideChar(CP_UTF8, 0, text, -1, w, n);
    if (!PostMessageW(bg_wnd, WM_BG_KEEP, (WPARAM)what, (LPARAM)w)) free(w);
}

/* explorer.csv in the state folder. */
static bool keep_file(wchar_t *out, int cap) {
    if (plat_env_get(L"CONQUEROR_STATE_DIR", out, cap)) return wcscat_s(out, (size_t)cap, L"\\explorer.csv") == 0;
    wchar_t *base = plat_known_folder(PLAT_FOLDER_LOCAL_APPDATA, 0);
    if (!base) return false;
    swprintf(out, cap, L"%ls\\" PLAT_APP_FOLDER L"\\explorer.csv", base);
    free(base);
    return true;
}

static char *keep_read(const wchar_t *file) {
    HANDLE f = CreateFileW(file, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (f == INVALID_HANDLE_VALUE) return NULL;
    LARGE_INTEGER size;
    DWORD got = 0;
    char *t = GetFileSizeEx(f, &size) && size.QuadPart < 4 * 1024 * 1024 ? malloc((size_t)size.QuadPart + 1) : NULL;
    if (t) t[ReadFile(f, t, (DWORD)size.QuadPart, &got, NULL) ? got : 0] = 0;
    CloseHandle(f);
    return t;
}

/* Adds the line, and gives the memory that File Explorer had after its last restart (0: not known). */
static uint64_t keep_log(const PlatExplorer *e, bool restart) {
    wchar_t file[MAX_PATH * 2], temp[MAX_PATH * 2 + 8];
    if (!keep_file(file, MAX_PATH * 2)) return 0;
    char *old = keep_read(file);
    KeepSample s = { unix_now(), e->ram, e->bytes, e->threads, e->handles, e->cpu_ms, restart };
    char *log = keep_log_add(old, &s);
    uint64_t settled = keep_settled(log);
    swprintf(temp, MAX_PATH * 2 + 8, L"%ls.new", file);
    HANDLE f = log ? CreateFileW(temp, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL) : INVALID_HANDLE_VALUE;
    if (f != INVALID_HANDLE_VALUE) {
        DWORD put = 0, n = (DWORD)strlen(log);
        bool ok = WriteFile(f, log, n, &put, NULL) && put == n;
        CloseHandle(f);
        if (!ok || !MoveFileExW(temp, file, MOVEFILE_REPLACE_EXISTING)) DeleteFileW(temp);
    }
    free(log);
    free(old);
    return settled;
}

static uint64_t judge_before;             /* the memory before the last automatic restart, until the check that compares it */
static int64_t judge_at;

static DWORD WINAPI keep_work(void *ctx) {
    KeepWork work = (KeepWork)(intptr_t)ctx;
    KeepMode mode = (KeepMode)plat_fm_option_value(PLAT_FM_OPT_KEEP);
    int64_t now = unix_now();
    PlatExplorer e;
    if (!plat_explorer_read(&e)) { InterlockedExchange(&keep_works, 0); return 0; }
    uint64_t settled = work == KEEP_WORK_CHECK ? keep_log(&e, false) : 0;
    if (work == KEEP_WORK_CHECK && judge_before && now - judge_at >= KEEP_CHECK_S) {
        if (!keep_worth(judge_before, e.ram) && mode == KEEP_AUTO) {
            plat_fm_set_option_value(PLAT_FM_OPT_KEEP, mode = KEEP_ASK);
            logf_("keeper: the restart gave too little memory back, so it asks from now on");
        }
        judge_before = 0;
    }
    uint64_t limit = (uint64_t)keep_limit_of(plat_fm_option_value(PLAT_FM_OPT_KEEP_LIMIT)) * 1024 * 1024;
    bool wanted = work == KEEP_WORK_CLICK || (e.ram > limit && (mode == KEEP_AUTO || (mode == KEEP_ASK && work == KEEP_WORK_CHECK &&
                  keep_may_ask(now, (int64_t)plat_fm_option_value(PLAT_FM_OPT_KEEP_ASKED) * 60))));
    PlatExplorerNow n;
    if (wanted && plat_explorer_now(&n)) {
        uint32_t done = plat_fm_option_value(PLAT_FM_OPT_KEEP_DONE);
        KeepFacts f = { n.screen_free, n.folder_window, n.copy_window, n.io, pc_locked || display_off, e.age, done ? now - (int64_t)done * 60 : -1 };
        KeepWhy why = keep_safe(&f, work == KEEP_WORK_CLICK || mode == KEEP_ASK);
        logf_("keeper: work %d, mode %d, %d MB, reason %d", work, mode, (int)(e.ram / 1048576), why);
        if (work != KEEP_WORK_CLICK && mode == KEEP_ASK) {
            if (why == KEEP_SAFE) {
                char q[200];
                keep_question(q, sizeof q, e.ram, settled && settled < e.ram ? e.ram - settled : 0);
                plat_fm_set_option_value(PLAT_FM_OPT_KEEP_ASKED, (uint32_t)(now / 60));
                keep_post(KEEP_MSG_ASK, q);
            }
        } else if (why != KEEP_SAFE) {
            if (work == KEEP_WORK_CLICK) keep_post(KEEP_MSG_TELL, keep_why_text(why));
        } else {
            PlatErr err = plat_explorer_restart(work == KEEP_WORK_CLICK);
            logf_("keeper: restart, error %u", (unsigned)err);
            if (work != KEEP_WORK_CLICK) plat_fm_set_option_value(PLAT_FM_OPT_KEEP_DONE, (uint32_t)(now / 60));
            if (err == PLAT_ERR_SUCCESS) {
                PlatExplorer after;
                if (plat_explorer_read(&after)) keep_log(&after, true);
                if (work != KEEP_WORK_CLICK) { judge_before = e.ram; judge_at = unix_now(); }
            } else if (err == PLAT_ERR_NOT_READY && mode == KEEP_AUTO) plat_fm_set_option_value(PLAT_FM_OPT_KEEP, KEEP_OFF);
            if (err != PLAT_ERR_SUCCESS && work == KEEP_WORK_CLICK) keep_post(KEEP_MSG_TELL, "File Explorer didn't restart.");
        }
    }
    InterlockedExchange(&keep_works, 0);
    return 0;
}

static void keep_start(KeepWork work) {
    if (InterlockedCompareExchange(&keep_works, 1, 0)) return;
    HANDLE t = CreateThread(NULL, 0, keep_work, (void *)(intptr_t)work, 0, NULL);
    if (t) CloseHandle(t);
    else InterlockedExchange(&keep_works, 0);
}

/* The timer, and the messages when the user locks the PC or the display goes off. */
static void keep_set(bool on) {
    if (on == keep_on) return;
    keep_on = on;
    if (on) {
        SetCoalescableTimer(bg_wnd, TIMER_KEEP, KEEP_CHECK_S * 1000, NULL, 60000);
        WTSRegisterSessionNotification(bg_wnd, NOTIFY_FOR_THIS_SESSION);
        display_note = RegisterPowerSettingNotification(bg_wnd, &GUID_CONSOLE_DISPLAY_STATE, DEVICE_NOTIFY_WINDOW_HANDLE);
    } else {
        KillTimer(bg_wnd, TIMER_KEEP);
        WTSUnRegisterSessionNotification(bg_wnd);
        if (display_note) UnregisterPowerSettingNotification(display_note);
        display_note = NULL;
        pc_locked = display_off = 0;
        if (toast_kind == TOAST_RESTART) toast_end();
    }
}

static void keep_away(bool away) {
    if (away && plat_fm_option_value(PLAT_FM_OPT_KEEP) == KEEP_AUTO) keep_start(KEEP_WORK_AWAY);
}

/* ---- new drives (5.3) ------------------------------------------------------------------------------------------ */

static uint32_t opt_drives;

/* Reads the name of the drive. This can wait for a slow drive, so it is on a thread. */
static DWORD WINAPI drive_work(void *ctx) {
    wchar_t letter = (wchar_t)(uintptr_t)ctx, root[] = { letter, L':', L'\\', 0 }, name[MAX_PATH + 1] = L"";
    UINT kind = GetDriveTypeW(root);
    if (kind != DRIVE_REMOVABLE && kind != DRIVE_FIXED && kind != DRIVE_CDROM) return 0;
    SetThreadErrorMode(SEM_FAILCRITICALERRORS, NULL);
    if (!GetVolumeInformationW(root, name, MAX_PATH + 1, NULL, NULL, NULL, NULL, 0)) {
        DWORD e = GetLastError();
        if (e == ERROR_NOT_READY || e == ERROR_NO_MEDIA_IN_DRIVE || e == ERROR_PATH_NOT_FOUND) return 0;     /* an empty card reader */
    }
    wchar_t *copy = _wcsdup(name);
    if (copy && !PostMessageW(bg_wnd, WM_BG_DRIVE, letter, (LPARAM)copy)) free(copy);
    return 0;
}

static void drive_arrived(const DEV_BROADCAST_HDR *h) {
    if (!opt_drives || !h || h->dbch_devicetype != DBT_DEVTYP_VOLUME) return;
    const DEV_BROADCAST_VOLUME *v = (const DEV_BROADCAST_VOLUME *)h;
    if (v->dbcv_flags & DBTF_NET) return;
    for (int i = 0; i < 26; i++) {
        if (!(v->dbcv_unitmask >> i & 1)) continue;
        HANDLE t = CreateThread(NULL, 0, drive_work, (void *)(uintptr_t)(L'A' + i), 0, NULL);
        if (t) CloseHandle(t);
    }
}

static void drive_open(wchar_t letter) {
    wchar_t root[] = { letter, L':', L'\\', 0 };
    if (GetFileAttributesW(root) != INVALID_FILE_ATTRIBUTES) start_conqueror(PLAT_FM_TO_FOLDER, root, NULL);
}

static void drive_ready(wchar_t letter, wchar_t *name) {
    logf_("drive %c: is ready", (char)letter);
    if (opt_drives == PLAT_FM_DRIVES_OPEN) drive_open(letter);
    else if (opt_drives == PLAT_FM_DRIVES_TELL) {
        wchar_t title[64];
        if (name[0]) swprintf(title, 64, L"%.40ls (%lc:) is ready", name, letter);
        else swprintf(title, 64, L"Drive %lc: is ready", letter);
        toast(TOAST_DRIVE, title, L"Click to open it in Conqueror.");
        toast_drive = letter;
    }
    free(name);
}

/* Reads the options again and starts or stops each part. Returns false when nothing is on (the helper stops). */
static bool refresh(void) {
    opt_watch = plat_fm_option(PLAT_FM_OPT_WATCH);
    opt_tray = plat_fm_option(PLAT_FM_OPT_TRAY);
    opt_jump = plat_fm_option(PLAT_FM_OPT_JUMP);
    if (opt_watch) watch_start();
    else watch_stop();
    PlatErr sep = plat_fm_set_separate(opt_watch);   /* the caught windows leave no memory in the process of the taskbar */
    if (sep != PLAT_ERR_SUCCESS) logf_("separate process: error %u", (unsigned)sep);
    tray(opt_tray);
    if (!shell_follow()) SetTimer(bg_wnd, TIMER_CONNECT, 1000, NULL);
    if (opt_jump && !jump_hook) {
        jump_hook = SetWindowsHookExW(WH_KEYBOARD_LL, jump_key, GetModuleHandleW(NULL), 0);
        if (!jump_hook) logf_("no keyboard hook (%lu)", GetLastError());
    } else if (!opt_jump && jump_hook) {
        UnhookWindowsHookEx(jump_hook);
        jump_hook = NULL;
    }
    opt_drives = plat_fm_option_value(PLAT_FM_OPT_DRIVES);
    PlatErr play = plat_fm_set_autoplay_off(opt_drives != PLAT_FM_DRIVES_WINDOWS);
    if (play != PLAT_ERR_SUCCESS) logf_("AutoPlay: error %u", (unsigned)play);
    keep_set(plat_fm_option(PLAT_FM_OPT_KEEP));
    opt_dialogs = plat_dialogs_state() != PLAT_DIALOGS_OFF;
    if (opt_dialogs) catch_start(self_dir);
    else catch_stop();
    logf_("options: watch %d, tray %d, jump %d, dialogs %d, keeper %d, drives %u", opt_watch, opt_tray, opt_jump, opt_dialogs, keep_on, (unsigned)opt_drives);
    return opt_dialogs || plat_fm_any_option();
}

static LRESULT CALLBACK bg_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == taskbar_created && taskbar_created) {   /* Explorer started again: add the icon again */
        logf_("taskbar created");
        if (opt_tray) tray(true);
        return 0;
    }
    switch (msg) {
    case WM_BG_REFRESH:
        if (!refresh()) DestroyWindow(h);
        return 0;
    case WM_TIMER:
        if (wp == TIMER_WATCH && !scan_windows(false)) KillTimer(h, TIMER_WATCH);
        else if (wp == TIMER_WATCH) SetTimer(h, TIMER_WATCH, 15, NULL);
        else if (wp == TIMER_CONNECT) shell_again();
        else if (wp == TIMER_KEEP) keep_start(KEEP_WORK_CHECK);
        return 0;
    case WM_BG_KEEP:
        toast(wp == KEEP_MSG_ASK ? TOAST_RESTART : TOAST_TELL, L"File Explorer", (const wchar_t *)lp);
        free((void *)lp);
        return 0;
    case WM_BG_DRIVE:
        drive_ready((wchar_t)wp, (wchar_t *)lp);
        return 0;
    case WM_BG_TOAST:
        if (LOWORD(lp) == NIN_BALLOONUSERCLICK || LOWORD(lp) == WM_LBUTTONUP) {
            int kind = toast_kind;
            toast_end();
            if (kind == TOAST_RESTART) keep_start(KEEP_WORK_CLICK);
            else if (kind == TOAST_DRIVE) drive_open(toast_drive);
        } else if (LOWORD(lp) == NIN_BALLOONTIMEOUT) toast_end();
        return 0;
    case WM_DEVICECHANGE:
        if (wp == DBT_DEVICEARRIVAL) drive_arrived((const DEV_BROADCAST_HDR *)lp);
        return TRUE;
    case WM_WTSSESSION_CHANGE:
        if (wp == WTS_SESSION_LOCK || wp == WTS_SESSION_UNLOCK) {
            InterlockedExchange(&pc_locked, wp == WTS_SESSION_LOCK);
            keep_away(wp == WTS_SESSION_LOCK);
        }
        return 0;
    case WM_POWERBROADCAST:
        if (wp == PBT_POWERSETTINGCHANGE && lp) {
            const POWERBROADCAST_SETTING *s = (const POWERBROADCAST_SETTING *)lp;
            if (IsEqualGUID(&s->PowerSetting, &GUID_CONSOLE_DISPLAY_STATE)) {
                InterlockedExchange(&display_off, s->Data[0] == 0);
                keep_away(s->Data[0] == 0);
            }
        }
        return TRUE;
    case WM_BG_SHELL:
        logf_("Explorer ended");
        shell_unfollow();
        connect_tries = 0;
        SetTimer(h, TIMER_CONNECT, 1000, NULL);
        return 0;
    case WM_BG_JUMP:
        dialog_jump();
        return 0;
    case WM_BG_TRAY:
        if (LOWORD(lp) == WM_LBUTTONUP) start_conqueror(PLAT_FM_TO_HOME, NULL, NULL);
        else if (LOWORD(lp) == WM_RBUTTONUP || LOWORD(lp) == WM_CONTEXTMENU) tray_menu();
        return 0;
    case WM_DESTROY:
        shell_unfollow();
        watch_stop();
        catch_stop();
        keep_set(false);
        toast_end();
        tray(false);
        if (jump_hook) { UnhookWindowsHookEx(jump_hook); jump_hook = NULL; }
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

static int background(bool quit) {
    /* one helper for each desktop: a test on a hidden desktop has its own, and does not find the one of the user */
    wchar_t desk[100] = L"", name[160];
    GetUserObjectInformationW(GetThreadDesktop(GetCurrentThreadId()), UOI_NAME, desk, sizeof desk - sizeof *desk, NULL);
    swprintf(name, 160, L"Local\\ConquerorOpenBackground%ls%ls", _wcsicmp(desk, L"Default") ? L"-" : L"", _wcsicmp(desk, L"Default") ? desk : L"");
    HANDLE mx = CreateMutexW(NULL, TRUE, name);
    bool other = GetLastError() == ERROR_ALREADY_EXISTS;
    if (other || quit) {   /* tell the helper that runs to read its options again, or to stop */
        HWND w = FindWindowW(BG_CLASS, NULL);
        if (w) PostMessageW(w, quit ? WM_CLOSE : WM_BG_REFRESH, 0, 0);
        if (mx) CloseHandle(mx);
        for (int i = 0; quit && w && i < 100 && FindWindowW(BG_CLASS, NULL); i++) Sleep(50);   /* the installer waits */
        return 0;
    }
    WNDCLASSW wc = { 0 };
    wc.lpfnWndProc = bg_proc;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.lpszClassName = BG_CLASS;
    RegisterClassW(&wc);
    bg_wnd = CreateWindowExW(WS_EX_TOOLWINDOW, BG_CLASS, L"Conqueror helper", WS_POPUP, 0, 0, 0, 0, NULL, NULL,
                             wc.hInstance, NULL);
    if (!bg_wnd) return 1;
    plat_dialogs_repair();
    taskbar_created = RegisterWindowMessageW(L"TaskbarCreated");
    plat_fm_publish_folder(NULL);   /* keep the shared memory while the helper runs */
    if (!refresh()) { DestroyWindow(bg_wnd); }
    MSG m;
    while (GetMessageW(&m, NULL, 0, 0) > 0) {
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }
    if (mx) { ReleaseMutex(mx); CloseHandle(mx); }
    return 0;
}

/* ---- main ---------------------------------------------------------------------------------------------------- */

/* After --set user or --undo user: Win+E goes through the watch on newer Windows builds, so the watch follows the
 * setting, and the Run value starts the helper at sign-in while an option is on. The caller starts the helper. */
static void user_options(bool on) {
    plat_fm_set_option(PLAT_FM_OPT_WATCH, on);
    plat_fm_set_autostart(plat_fm_any_option() || plat_dialogs_state() != PLAT_DIALOGS_OFF);
}

static PlatFmScope scope_arg(int argc, wchar_t **argv) {
    return argc > 2 && _wcsicmp(argv[2], L"all") == 0 ? PLAT_FM_ALL : PLAT_FM_USER;
}

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE prev, PWSTR line, int show) {
    (void)inst; (void)prev; (void)line; (void)show;
    t0 = GetTickCount64();
    GetModuleFileNameW(NULL, self_dir, MAX_PATH * 2);
    wchar_t *slash = wcsrchr(self_dir, L'\\');
    if (slash) slash[1] = 0;
    CoInitializeEx(NULL, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    int argc = 0;
    wchar_t **argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    int rc = 0;
    if (argc > 1 && _wcsicmp(argv[1], L"--set") == 0) {
        wchar_t self[MAX_PATH * 2];
        GetModuleFileNameW(NULL, self, MAX_PATH * 2);
        PlatFmScope scope = scope_arg(argc, argv);
        rc = (int)plat_fm_set(scope, self);
        if (rc == 0 && scope == PLAT_FM_USER) user_options(true);
        logf_("set %ls: %d", argc > 2 ? argv[2] : L"user", rc);
    } else if (argc > 1 && _wcsicmp(argv[1], L"--undo") == 0) {
        PlatFmScope scope = scope_arg(argc, argv);
        rc = (int)plat_fm_undo(scope);
        if (scope == PLAT_FM_USER) {   /* the uninstaller stops the helper, so do it here */
            plat_fm_set_option(PLAT_FM_OPT_KEEP, false);
            plat_fm_set_option(PLAT_FM_OPT_DRIVES, false);
            plat_fm_set_separate(false);
            plat_fm_set_autoplay_off(false);
        }
        if (rc == 0 && scope == PLAT_FM_USER) user_options(false);
        logf_("undo %ls: %d", argc > 2 ? argv[2] : L"user", rc);
    } else if (argc > 1 && _wcsicmp(argv[1], L"--set-dialogs") == 0) {
        rc = (int)plat_dialogs_set();
        if (rc == 0) plat_fm_set_autostart(true);   /* the helper catches the dialogs that the DLL does not get */
        logf_("set dialogs: %d", rc);
    } else if (argc > 1 && _wcsicmp(argv[1], L"--undo-dialogs") == 0) {
        rc = (int)plat_dialogs_undo();
        if (!plat_fm_any_option()) plat_fm_set_autostart(false);
        logf_("undo dialogs: %d", rc);
    } else if (argc > 1 && _wcsicmp(argv[1], L"--catch-dialogs") == 0) {   /* for the tests: this part only, on this desktop */
        MSG m;
        catch_start(self_dir);
        while (GetMessageW(&m, NULL, 0, 0) > 0) DispatchMessageW(&m);
        catch_stop();
    } else if (argc > 1 && (_wcsicmp(argv[1], L"--background") == 0 || _wcsicmp(argv[1], L"--quit") == 0)) {
        rc = background(_wcsicmp(argv[1], L"--quit") == 0);
    } else {
        /* The shell puts a drive root into "%1" as D:\ and the command line then gives D:" for it. A path can not
         * have a quote, so a quote at the end is that backslash. */
        size_t n = argc > 1 ? wcslen(argv[1]) : 0;
        if (n && argv[1][n - 1] == L'"') argv[1][n - 1] = L'\\';
        rc = launcher(argc > 1 ? argv[1] : NULL);
    }
    LocalFree(argv);
    CoUninitialize();
    return rc;
}
