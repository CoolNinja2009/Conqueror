/* fm_helper.c: ConquerorOpen.exe, the default file manager helper (docs/plans/m14-default-fm.md).
 *
 *     ConquerorOpen.exe [path]            the launcher: the shell runs it for a folder open and for Win+E
 *     ConquerorOpen.exe --set user|all    sets the default file manager (all: needs an administrator). For this
 *                                         user it also turns on the Explorer watch and the start at sign-in, as
 *                                         Settings does (setup runs this; ui_fm.c set_user does the same).
 *     ConquerorOpen.exe --undo user|all   puts the earlier values back (user: also turns off the watch)
 *     ConquerorOpen.exe --background      the background helper: the Explorer watch, the tray icon, the dialog jump
 *     ConquerorOpen.exe --quit            stops the background helper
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

#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <wchar.h>

#include "../../plat_fm.h"

/* ---- the log ---------------------------------------------------------------------------------------------- */

static ULONGLONG t0;

static void logf_(const char *fmt, ...) {
    wchar_t path[MAX_PATH];
    if (!GetEnvironmentVariableW(L"CONQUEROR_FM_LOG", path, MAX_PATH)) return;
    FILE *f = _wfopen(path, L"a");
    if (!f) return;
    fprintf(f, "%llu ", (unsigned long long)(GetTickCount64() - t0));
    va_list ap;
    va_start(ap, fmt);
    vfprintf(f, fmt, ap);
    va_end(ap);
    fputc('\n', f);
    fclose(f);
}

static void u8(char *out, int cap, const wchar_t *w) {
    if (!WideCharToMultiByte(CP_UTF8, 0, w ? w : L"", -1, out, cap, NULL, NULL)) out[0] = 0;
}

/* ---- Conqueror ---------------------------------------------------------------------------------------------- */

static wchar_t self_dir[MAX_PATH * 2];   /* the folder of the helper, with the last backslash */

static void conqueror_exe(wchar_t *out, int cap) { swprintf(out, cap, L"%lsConqueror.exe", self_dir); }

/* select: the name of an item of the folder to select in the new window (NULL or empty: none). */
static bool start_conqueror(PlatFmTarget target, const wchar_t *path, const wchar_t *select) {
    wchar_t exe[MAX_PATH * 2], cmd[MAX_PATH * 6];
    conqueror_exe(exe, MAX_PATH * 2);
    const wchar_t *arg = target == PLAT_FM_TO_PC ? L":pc" : target == PLAT_FM_TO_HOME ? L":home" : path;
    if (select && select[0] && target == PLAT_FM_TO_FOLDER)
        swprintf(cmd, MAX_PATH * 6, L"\"%ls\" --fm \"%ls\" --select \"%ls\"", exe, arg, select);
    else
        swprintf(cmd, MAX_PATH * 6, L"\"%ls\" --fm \"%ls\"", exe, arg);
    STARTUPINFOW si = { sizeof si };
    PROCESS_INFORMATION pi;
    AllowSetForegroundWindow(ASFW_ANY);   /* the new window comes to the front, as the shell let us do */
    if (!CreateProcessW(exe, cmd, NULL, NULL, FALSE, 0, NULL, self_dir, &si, &pi)) return false;
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    char p8[MAX_PATH * 3];
    u8(p8, sizeof p8, arg);
    char s8[MAX_PATH * 3];
    u8(s8, sizeof s8, select);
    logf_("conqueror %s%s%s", p8, select && select[0] ? " select " : "", s8);
    return true;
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

/* The launcher for a path that only Explorer shows: when explorer.exe started us and one of its windows shows the
 * Control Panel or a parent of the path (a click inside that window), navigate that window. Else a new window. */
static bool launched_by_explorer(void) {
    DWORD shell_pid = 0;
    GetWindowThreadProcessId(GetShellWindow(), &shell_pid);
    if (!shell_pid) return false;
    /* the parent process id, from the process list */
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return false;
    PROCESSENTRY32W pe = { sizeof pe };
    bool hit = false;
    for (BOOL more = Process32FirstW(snap, &pe); more; more = Process32NextW(snap, &pe))
        if (pe.th32ProcessID == GetCurrentProcessId()) { hit = pe.th32ParentProcessID == shell_pid; break; }
    CloseHandle(snap);
    return hit;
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

static int launcher(const wchar_t *path) {
    wchar_t exe[MAX_PATH * 2];
    conqueror_exe(exe, MAX_PATH * 2);
    if (GetFileAttributesW(exe) == INVALID_FILE_ATTRIBUTES) {   /* Conqueror is gone: give the folders back */
        plat_fm_undo(PLAT_FM_USER);
        plat_fm_undo(PLAT_FM_ALL);   /* works only with an administrator; the user keys win for this user anyway */
        plat_fm_set_autostart(false);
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
    if (start_conqueror(t, path, NULL)) return 0;
    logf_("Conqueror did not start: explorer %s", p8);
    return plat_fm_open_in_explorer(path) ? 0 : 1;
}

/* ---- the background helper ------------------------------------------------------------------------------------ */

#define BG_CLASS L"ConquerorOpenBackground"
#define WM_BG_REFRESH (WM_APP + 1)
#define WM_BG_TRAY    (WM_APP + 2)
#define TIMER_WATCH   1
#define WM_BG_JUMP    (WM_APP + 3)
#define MAX_SEEN      256

static HWND bg_wnd;
static UINT taskbar_created;
static bool opt_watch, opt_tray, opt_jump, tray_shown;
static HHOOK jump_hook;
static IShellWindows *shell_windows;
static IConnectionPoint *cp;
static DWORD cp_cookie;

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
    tray_shown = Shell_NotifyIconW(tray_shown ? NIM_MODIFY : NIM_ADD, &nid) != 0;
    if (icon) DestroyIcon(icon);
    logf_("tray icon: %d", tray_shown);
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

/* Reads the options again and starts or stops each part. Returns false when nothing is on (the helper stops). */
static bool refresh(void) {
    opt_watch = plat_fm_option(PLAT_FM_OPT_WATCH);
    opt_tray = plat_fm_option(PLAT_FM_OPT_TRAY);
    opt_jump = plat_fm_option(PLAT_FM_OPT_JUMP);
    if (opt_watch) watch_start();
    else watch_stop();
    tray(opt_tray);
    if (opt_jump && !jump_hook) {
        jump_hook = SetWindowsHookExW(WH_KEYBOARD_LL, jump_key, GetModuleHandleW(NULL), 0);
        if (!jump_hook) logf_("no keyboard hook (%lu)", GetLastError());
    } else if (!opt_jump && jump_hook) {
        UnhookWindowsHookEx(jump_hook);
        jump_hook = NULL;
    }
    logf_("options: watch %d, tray %d, jump %d", opt_watch, opt_tray, opt_jump);
    return opt_watch || opt_tray || opt_jump;
}

static LRESULT CALLBACK bg_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == taskbar_created && taskbar_created) {   /* Explorer started again: add the icon again */
        tray_shown = false;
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
        return 0;
    case WM_BG_JUMP:
        dialog_jump();
        return 0;
    case WM_BG_TRAY:
        if (LOWORD(lp) == WM_LBUTTONUP) start_conqueror(PLAT_FM_TO_HOME, NULL, NULL);
        else if (LOWORD(lp) == WM_RBUTTONUP || LOWORD(lp) == WM_CONTEXTMENU) tray_menu();
        return 0;
    case WM_DESTROY:
        watch_stop();
        tray(false);
        if (jump_hook) { UnhookWindowsHookEx(jump_hook); jump_hook = NULL; }
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

static int background(bool quit) {
    HANDLE mx = CreateMutexW(NULL, TRUE, L"Local\\ConquerorOpenBackground");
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
    plat_fm_set_autostart(plat_fm_option(PLAT_FM_OPT_WATCH) || plat_fm_option(PLAT_FM_OPT_TRAY) ||
                          plat_fm_option(PLAT_FM_OPT_JUMP));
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
        if (rc == 0 && scope == PLAT_FM_USER) user_options(false);
        logf_("undo %ls: %d", argc > 2 ? argv[2] : L"user", rc);
    } else if (argc > 1 && (_wcsicmp(argv[1], L"--background") == 0 || _wcsicmp(argv[1], L"--quit") == 0)) {
        rc = background(_wcsicmp(argv[1], L"--quit") == 0);
    } else {
        rc = launcher(argc > 1 ? argv[1] : NULL);
    }
    LocalFree(argv);
    CoUninitialize();
    return rc;
}
