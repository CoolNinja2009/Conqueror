/* dialog_catch.c: a part of the background helper (ConquerorOpen.exe --background). It gives Conqueror the Open and Save
 * dialogs of Windows that do not go through ConquerorDialog.dll: GetOpenFileName and GetSaveFileName, packaged apps, and apps
 * that change the real dialog in a way that the DLL cannot follow.
 *
 * No code goes into the app. The helper sees the window of the dialog, makes it transparent and disables it. Then it reads the
 * parts of the dialog and shows the picker (docs/notes/dialog-protocol.md). For the answer, it writes the path into the name box
 * of the hidden dialog and presses OK, so the app gets the result from its own dialog, with its own checks.
 *
 * The rule: an app never loses its dialog. Each failure makes the Windows dialog visible again. When the helper itself ends, the
 * picker does this (plat_window_give_back), and the next start of the helper looks for hidden dialogs. */
#define COBJMACROS
#include "dialog_catch.h"
#include "dialog_wire.h"

#include <commctrl.h>
#include <process.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <uiautomation.h>

#include "../../plat_window.h"
#include "../../../json.h"

/* The fixed numbers of the parts, from dlgs.h: the same in all languages. */
enum { ID_NAME_COMBO = 0x47C, ID_NAME_EDIT = 0x480, ID_SAVE_EDIT = 0x3E9, ID_TYPES = 0x470, ID_VIEW = 0x461, ID_LOOK_IN = 0x443,
       ID_READ_ONLY = 0x410 };
/* Texts of comdlg32.dll in the language of the user */
enum { TEXT_SAVE_IN = 368, TEXT_CONFIRM = 435 };

#define MAX_EXTRA 24
#define MAKE_MS 3000       /* the time for an app to make the controls of a dialog */
#define SHOW_MS 15000      /* the time to show it after that. Then the helper does not wait any more */
#define SEND_MS 1500

typedef enum ExtraKind { EX_COMBO, EX_CHECK, EX_RADIO, EX_EDIT, EX_BUTTON } ExtraKind;
static const char *const extra_words[] = { "combo", "check", "radio", "edit", "button" };
typedef struct Extra { ExtraKind kind; HWND h, first; } Extra;   /* first: the first button of the same radio group */

/* What only UI Automation of Windows tells. It can take seconds when the app is busy, so it has a thread of its own, and both
 * threads hold this. */
typedef struct Facts {
    volatile LONG refs;
    HANDLE done;
    HWND view, combo[MAX_EXTRA];   /* view: is a selection of several files possible? combo: the lists, NULL for other controls */
    bool many;
    int types;                     /* the list of the file types, or -1 */
    BSTR name[MAX_EXTRA];          /* the labels of the lists */
} Facts;

typedef struct Catch {
    HWND dlg, front, edit, types, look_in, view, address;   /* front: the window of the app, the owner of the picker */
    bool dui, folder, save, many;
    Facts *facts;
    Extra extra[MAX_EXTRA];
    int n_extra;
    wchar_t exe[MAX_PATH * 2];
    HANDLE pipe;
    OVERLAPPED ov;
    bool pending;
    char *in;
    size_t have, cap;
    wchar_t *asked;            /* the file that the user agreed to replace */
    HWND before[64];           /* the windows of the thread of the app before OK */
    HWND late;                 /* a message that came after press_ok stopped its wait */
    int n_before, silent;      /* silent: how many times the app refused a name and told nothing */
} Catch;

typedef enum End { END_NONE, END_OK, END_CANCEL, END_GONE, END_BROKEN } End;

static HWINEVENTHOOK hook_make, hook_show;
static wchar_t picker_path[MAX_PATH * 2];
static volatile LONG stopping, running;
static HWND volatile busy[24];   /* the dialogs that have a thread now */

/* ---- windows of other processes ---------------------------------------------------------------------------------- */

static bool class_is(HWND h, const wchar_t *want) {
    wchar_t c[64];
    return h && GetClassNameW(h, c, 64) && !wcscmp(c, want);
}

static LRESULT ask(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    DWORD_PTR r = 0;
    return SendMessageTimeoutW(h, msg, wp, lp, SMTO_ABORTIFHUNG, SEND_MS, &r) ? (LRESULT)r : 0;
}

/* The text of a control, or an empty text. The caller frees it. */
static wchar_t *text_of(HWND h) {
    int n = h ? (int)ask(h, WM_GETTEXTLENGTH, 0, 0) : 0;
    if (n < 0 || n > 1 << 20) n = 0;
    wchar_t *t = calloc((size_t)n + 2, sizeof *t);
    if (t && n) ask(h, WM_GETTEXT, (WPARAM)n + 1, (LPARAM)t);
    return t;
}

static bool system_text(UINT id, wchar_t *out, int cap) {
    HMODULE m = LoadLibraryExW(L"comdlg32.dll", NULL, LOAD_LIBRARY_AS_DATAFILE | LOAD_LIBRARY_AS_IMAGE_RESOURCE);
    int n = m ? LoadStringW(m, id, out, cap) : 0;
    if (m) FreeLibrary(m);
    return n > 0;
}

/* True for an Open, Save or Select folder dialog of Windows. */
static bool is_file_dialog(HWND h) {
    if (!class_is(h, L"#32770") || !GetDlgItem(h, IDOK) || !GetDlgItem(h, IDCANCEL)) return false;
    if (FindWindowExW(h, NULL, L"DUIViewWndClassName", NULL)) return true;
    return class_is(GetDlgItem(h, ID_VIEW), L"SHELLDLL_DefView") && (GetDlgItem(h, ID_NAME_COMBO) || GetDlgItem(h, ID_NAME_EDIT));
}

/* The same before Windows shows it: only the controls of its template are there, and the view is not. */
static bool will_be_file_dialog(HWND h) {
    enum { ID_LIST = 0x460, ID_HELP = 0x40E, ID_LABEL = 0x442 };
    return class_is(h, L"#32770") && GetDlgItem(h, IDOK) && GetDlgItem(h, IDCANCEL) && GetDlgItem(h, ID_LIST) && GetDlgItem(h, ID_HELP) &&
           (GetDlgItem(h, ID_NAME_COMBO) || GetDlgItem(h, ID_NAME_EDIT) || GetDlgItem(h, ID_LABEL) || is_file_dialog(h));
}

static bool program_of(HWND h, wchar_t *out, DWORD cap) {
    DWORD pid = 0;
    GetWindowThreadProcessId(h, &pid);
    HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    bool ok = p && QueryFullProcessImageNameW(p, 0, out, &cap);
    if (p) CloseHandle(p);
    return ok;
}

/* True when this dialog stays as it is: the app is on the list, the DLL shows it on purpose, or Conqueror asked for it. */
static bool leave(HWND h, wchar_t *exe, DWORD cap) {
    wchar_t name[80];
    if (!program_of(h, exe, cap) || app_keeps(exe) || !_wcsicmp(exe, picker_path)) return true;
    leave_name(name, 80, GetWindowThreadProcessId(h, NULL));
    HANDLE ev = OpenEventW(SYNCHRONIZE, FALSE, name);
    if (ev) CloseHandle(ev);
    return ev != NULL;
}

/* ---- the parts of a dialog ----------------------------------------------------------------------------------------- */

/* The path from the control to the dialog has only frames of the dialog itself and of the controls of the app. So this skips the
 * address bar, the search box and the folder tree. */
static bool in_app_area(HWND h, HWND dlg) {
    static const wchar_t *const ok[] = { L"FloatNotifySink", L"RadioButtonList", L"DirectUIHWND", L"DUIViewWndClassName", L"#32770" };
    for (h = GetAncestor(h, GA_PARENT); h && h != dlg; h = GetAncestor(h, GA_PARENT)) {
        size_t i = 0;
        while (i < ARRAYSIZE(ok) && !class_is(h, ok[i])) i++;
        if (i == ARRAYSIZE(ok)) return false;
    }
    return h != NULL;
}

static void add_extra(Catch *c, ExtraKind k, HWND h) {
    if (c->n_extra == MAX_EXTRA) return;
    Extra *e = &c->extra[c->n_extra];
    e->kind = k;
    e->h = e->first = h;
    if (k == EX_RADIO && c->n_extra && e[-1].kind == EX_RADIO && GetAncestor(e[-1].h, GA_PARENT) == GetAncestor(h, GA_PARENT) &&
        !(GetWindowLongPtrW(h, GWL_STYLE) & WS_GROUP)) e->first = e[-1].first;
    c->n_extra++;
}

static BOOL CALLBACK each_child(HWND h, LPARAM lp) {
    Catch *c = (Catch *)lp;
    wchar_t cls[64];
    int id = GetDlgCtrlID(h);
    HWND up = GetAncestor(h, GA_PARENT);
    if (!GetClassNameW(h, cls, 64)) return TRUE;
    if (!wcscmp(cls, L"DUIViewWndClassName")) c->dui = true;
    if (id == ID_VIEW && !wcscmp(cls, L"SHELLDLL_DefView")) c->view = h;
    if (!wcscmp(cls, L"ToolbarWindow32") && class_is(up, L"Breadcrumb Parent")) c->address = h;
    if (id == ID_LOOK_IN && up == c->dlg) c->look_in = h;
    if (!IsWindowVisible(h)) return TRUE;
    bool edit = !wcscmp(cls, L"Edit"), combo = !wcscmp(cls, L"ComboBox"), button = !wcscmp(cls, L"Button");
    LONG_PTR style = GetWindowLongPtrW(h, GWL_STYLE);
    if (edit && class_is(up, L"ComboBox") && !c->edit) {
        if (id == ID_NAME_COMBO) { c->edit = h; return TRUE; }
        if (id == ID_SAVE_EDIT && class_is(GetAncestor(up, GA_PARENT), L"FloatNotifySink")) { c->edit = h; c->save = true; return TRUE; }
    }
    if (edit && id == ID_NAME_EDIT && up == c->dlg) { c->edit = h; return TRUE; }
    if (combo && id == ID_TYPES && up == c->dlg) { c->types = h; return TRUE; }
    if (!in_app_area(h, c->dlg) || (up == c->dlg && id != ID_READ_ONLY)) return TRUE;
    if (combo && (style & 3) == CBS_DROPDOWNLIST && (!(style & (CBS_OWNERDRAWFIXED | CBS_OWNERDRAWVARIABLE)) || (style & CBS_HASSTRINGS)))
        add_extra(c, EX_COMBO, h);
    else if (edit && !class_is(up, L"ComboBox") && !(style & ES_READONLY)) add_extra(c, EX_EDIT, h);
    else if (button) {
        int k = (int)(style & BS_TYPEMASK);
        if (k == BS_CHECKBOX || k == BS_AUTOCHECKBOX || k == BS_3STATE || k == BS_AUTO3STATE) add_extra(c, EX_CHECK, h);
        else if (k == BS_RADIOBUTTON || k == BS_AUTORADIOBUTTON) add_extra(c, EX_RADIO, h);
        else if (k == BS_PUSHBUTTON || k == BS_DEFPUSHBUTTON) add_extra(c, EX_BUTTON, h);
    }
    return TRUE;
}

static void facts_drop(Facts *f) {
    if (!f || InterlockedDecrement(&f->refs)) return;
    for (int i = 0; i < MAX_EXTRA; i++) SysFreeString(f->name[i]);
    if (f->done) CloseHandle(f->done);
    free(f);
}

static unsigned __stdcall read_facts(void *arg) {
    static const CLSID cuia = { 0xff48dba4, 0x60ef, 0x4201, { 0xaa, 0x87, 0x54, 0x10, 0x3e, 0xef, 0x59, 0x4e } };
    static const IID iuia = { 0x30cbe57d, 0xd9d0, 0x452a, { 0xab, 0x13, 0x7a, 0xc5, 0xac, 0x48, 0x25, 0xee } };
    Facts *f = arg;
    IUIAutomation *a = NULL;
    IUIAutomationElement *e = NULL, *list = NULL;
    IUIAutomationCondition *cond = NULL;
    CoInitializeEx(NULL, COINIT_MULTITHREADED);
    if (SUCCEEDED(CoCreateInstance(&cuia, NULL, CLSCTX_INPROC_SERVER, &iuia, (void **)&a))) {
        if (f->view && SUCCEEDED(IUIAutomation_ElementFromHandle(a, f->view, &e)) && e) {
            VARIANT yes = { .vt = VT_BOOL }, many = { 0 };
            yes.boolVal = VARIANT_TRUE;
            if (SUCCEEDED(IUIAutomation_CreatePropertyCondition(a, UIA_IsSelectionPatternAvailablePropertyId, yes, &cond)) && cond) {
                if (SUCCEEDED(IUIAutomationElement_FindFirst(e, TreeScope_Descendants, cond, &list)) && list) {
                    if (SUCCEEDED(IUIAutomationElement_GetCurrentPropertyValue(list, UIA_SelectionCanSelectMultiplePropertyId, &many)))
                        f->many = many.vt == VT_BOOL && many.boolVal != VARIANT_FALSE;
                    VariantClear(&many);
                    IUIAutomationElement_Release(list);
                }
                IUIAutomationCondition_Release(cond);
            }
            IUIAutomationElement_Release(e);
        }
        for (int i = 0; i < MAX_EXTRA; i++) {
            BSTR id = NULL;
            e = NULL;
            if (!f->combo[i] || FAILED(IUIAutomation_ElementFromHandle(a, f->combo[i], &e)) || !e) continue;
            if (f->types < 0 && SUCCEEDED(IUIAutomationElement_get_CurrentAutomationId(e, &id)) && id && !wcscmp(id, L"FileTypeControlHost"))
                f->types = i;
            else IUIAutomationElement_get_CurrentName(e, &f->name[i]);
            SysFreeString(id);
            IUIAutomationElement_Release(e);
        }
        IUIAutomation_Release(a);
    }
    SetEvent(f->done);
    facts_drop(f);
    CoUninitialize();
    return 0;
}

static wchar_t *combo_text(HWND h, int i) {
    LRESULT n = ask(h, CB_GETLBTEXTLEN, (WPARAM)i, 0);
    if (n < 0 || n > 8192) n = 0;
    wchar_t *t = calloc((size_t)n + 2, sizeof *t);
    if (t && n) ask(h, CB_GETLBTEXT, (WPARAM)i, (LPARAM)t);
    return t;
}

/* Starts the thread for the facts of this dialog. The lists of a Save dialog are necessary for the request, so it waits for them. In
 * an Open dialog the picker does not wait: "several files" goes to it later (talk). */
static void start_facts(Catch *c) {
    int lists = 0, only = -1;
    for (int i = 0; i < c->n_extra; i++) if (c->extra[i].kind == EX_COMBO) { lists++; only = i; }
    if (c->save && lists == 1) {   /* the usual Save dialog: one list with patterns such as (*.txt) */
        wchar_t *t = combo_text(c->extra[only].h, 0);
        bool types = t && wcsstr(t, L"(*");
        free(t);
        if (types) { c->types = c->extra[only].h; return; }
    }
    bool several = c->dui && c->view && !c->save && !c->folder;
    if (!several && !lists) return;
    Facts *f = calloc(1, sizeof *f);
    if (!f) return;
    f->refs = 1;
    f->types = -1;
    f->done = CreateEventW(NULL, TRUE, FALSE, NULL);
    f->view = several ? c->view : NULL;
    for (int i = 0; i < c->n_extra; i++) if (c->extra[i].kind == EX_COMBO) f->combo[i] = c->extra[i].h;
    InterlockedIncrement(&f->refs);
    uintptr_t t = f->done ? _beginthreadex(NULL, 0, read_facts, f, 0, NULL) : 0;
    if (!t) { InterlockedDecrement(&f->refs); facts_drop(f); return; }
    CloseHandle((HANDLE)t);
    c->facts = f;
    if (lists && WaitForSingleObject(f->done, 1500) == WAIT_OBJECT_0 && f->types >= 0) c->types = c->extra[f->types].h;
}

/* The label of a list, or NULL. */
static const wchar_t *facts_name(Catch *c, int i) {
    return c->facts && WaitForSingleObject(c->facts->done, 0) == WAIT_OBJECT_0 ? c->facts->name[i] : NULL;
}

static bool read_parts(Catch *c) {
    for (int i = 0; i < 25; i++) {   /* a slow dialog makes its last parts just after it shows */
        c->edit = c->types = c->look_in = c->view = c->address = NULL;
        c->n_extra = 0;
        c->save = c->dui = false;
        EnumChildWindows(c->dlg, each_child, (LPARAM)c);
        if (c->edit || !IsWindow(c->dlg)) break;
        Sleep(20);
    }
    if (!c->edit) return false;
    c->folder = c->dui && GetDlgCtrlID(c->edit) == ID_NAME_EDIT;
    if (c->look_in && !c->dui) {   /* the old layout is the same for Open and Save, but this text is not */
        wchar_t want[80], *t = text_of(c->look_in);
        c->save = t && system_text(TEXT_SAVE_IN, want, 80) && !wcscmp(t, want);
        free(t);
        HWND list = c->view ? FindWindowExW(c->view, NULL, WC_LISTVIEWW, NULL) : NULL;
        c->many = !c->save && list && !(GetWindowLongPtrW(list, GWL_STYLE) & LVS_SINGLESEL);
    }
    start_facts(c);
    return true;
}

/* The folder that the dialog shows. The address bar has "Address: C:\Users", and for some folders only the name. */
static bool folder_of_dialog(Catch *c, wchar_t *out, int cap) {
    static const KNOWNFOLDERID *const known[] = { &FOLDERID_Desktop, &FOLDERID_Documents, &FOLDERID_Downloads, &FOLDERID_Music,
                                                  &FOLDERID_Pictures, &FOLDERID_Videos };
    out[0] = 0;
    wchar_t *t = c->address ? text_of(c->address) : NULL;
    size_t n = t ? wcslen(t) : 0;
    for (size_t i = 0; i + 2 < n && !out[0]; i++)
        if ((t[i + 1] == L':' && t[i + 2] == L'\\') || (t[i] == L'\\' && t[i + 1] == L'\\')) wcsncpy_s(out, (size_t)cap, t + i, _TRUNCATE);
    for (size_t k = 0; n && k < ARRAYSIZE(known) && !out[0]; k++) {
        PIDLIST_ABSOLUTE id = NULL;
        PWSTR name = NULL, path = NULL;
        if (SUCCEEDED(SHGetKnownFolderIDList(known[k], 0, NULL, &id)) && SUCCEEDED(SHGetNameFromIDList(id, SIGDN_NORMALDISPLAY, &name))) {
            size_t m = wcslen(name);
            if (n > m && !_wcsicmp(t + n - m, name) && (t[n - m - 1] == L' ' || t[n - m - 1] == L'\\') &&
                SUCCEEDED(SHGetKnownFolderPath(known[k], 0, NULL, &path))) wcsncpy_s(out, (size_t)cap, path, _TRUNCATE);
        }
        CoTaskMemFree(path);
        CoTaskMemFree(name);
        CoTaskMemFree(id);
    }
    free(t);
    return out[0] != 0;
}

/* The pattern in a label such as "Text (*.txt;*.log)", or "*.*" when the label does not have one. */
static wchar_t *pattern_of(const wchar_t *label) {
    const wchar_t *open = wcsrchr(label, L'('), *end = open ? wcschr(open, L')') : NULL;
    if (!open || !end || !wcschr(open, L'*') || wcschr(open, L'*') > end) return _wcsdup(L"*.*");
    wchar_t *p = calloc((size_t)(end - open) + 1, sizeof *p);
    int n = 0;
    for (const wchar_t *s = open + 1; p && s < end; s++) if (*s != L' ') p[n++] = *s == L',' ? L';' : *s;
    return p;
}

/* ---- the messages to the picker --------------------------------------------------------------------------------------- */

static void put_extras(Catch *c, Buf *b) {
    puts_(b, ",\"controls\":[");
    bool first = true;
    for (int i = 0; i < c->n_extra; i++) {
        Extra *e = &c->extra[i];
        if (e->h == c->types || e->first != e->h) continue;   /* a radio group is one control */
        wchar_t *t = e->kind == EX_COMBO || e->kind == EX_RADIO ? NULL : text_of(e->h);
        puts_(b, first ? "{\"kind\":\"" : ",{\"kind\":\"");
        first = false;
        puts_(b, extra_words[e->kind]);
        puts_(b, "\"");
        put_num(b, "id", i + 1);
        put_num(b, "state", IsWindowEnabled(e->h) ? 3 : 2);
        if (e->kind == EX_COMBO) put_str(b, "label", facts_name(c, i));
        else if (e->kind == EX_EDIT) put_str(b, "text", t);
        else if (t) put_str(b, "label", t);
        if (e->kind == EX_CHECK) put_num(b, "on", ask(e->h, BM_GETCHECK, 0, 0) == BST_CHECKED);
        if (e->kind == EX_COMBO) {
            int n = (int)ask(e->h, CB_GETCOUNT, 0, 0);
            put_num(b, "selected", ask(e->h, CB_GETCURSEL, 0, 0) + 1);
            puts_(b, ",\"items\":[");
            for (int k = 0; k < n && k < 500; k++) {
                wchar_t *w = combo_text(e->h, k);
                puts_(b, k ? ",{\"state\":3" : "{\"state\":3");
                put_num(b, "id", k + 1);
                put_str(b, "label", w);
                puts_(b, "}");
                free(w);
            }
            puts_(b, "]");
        } else if (e->kind == EX_RADIO) {
            int on = 0;
            for (int k = i; k < c->n_extra; k++)
                if (c->extra[k].first == e->h && ask(c->extra[k].h, BM_GETCHECK, 0, 0) == BST_CHECKED) on = k + 1;
            put_num(b, "selected", on);
            puts_(b, ",\"items\":[");
            for (int k = i; k < c->n_extra; k++) {
                if (c->extra[k].first != e->h) continue;
                wchar_t *w = text_of(c->extra[k].h);
                puts_(b, k > i ? ",{\"state\":3" : "{\"state\":3");
                put_num(b, "id", k + 1);
                put_str(b, "label", w);
                puts_(b, "}");
                free(w);
            }
            puts_(b, "]");
        }
        puts_(b, "}");
        free(t);
    }
    puts_(b, "]");
}

enum { FOLDERS = 0x20, FILES_ONLY = 0x40, OVERWRITE = 0x2, MANY = 0x200 };   /* FOS_ values */
static int options_of(const Catch *c) { return FILES_ONLY | (c->folder ? FOLDERS : 0) | (c->save ? OVERWRITE : 0) | (c->many ? MANY : 0); }

static bool send_open(Catch *c) {
    Buf b = { 0 };
    wchar_t folder[2048];
    for (int i = 0; i < 20 && c->address && !folder_of_dialog(c, folder, 2048); i++) Sleep(15);   /* it comes a moment later */
    folder_of_dialog(c, folder, 2048);
    wchar_t *title = text_of(c->dlg), *ok = text_of(GetDlgItem(c->dlg, IDOK)), *name = text_of(c->edit);
    puts_(&b, "{\"type\":\"open\",\"v\":1,\"mode\":");
    puts_(&b, c->save ? "\"save\"" : "\"open\"");
    put_num(&b, "options", options_of(c));
    put_str(&b, "title", title);
    put_str(&b, "ok", ok);
    put_str(&b, "name", c->folder ? L"" : name);
    put_num(&b, "name_rev", 1);
    put_num(&b, "type_rev", 1);
    put_str(&b, "folder", folder);
    put_num(&b, "folder_rev", 1);
    put_num(&b, "owner", (long long)(intptr_t)c->front);
    put_num(&b, "hidden", (long long)(intptr_t)c->dlg);
    put_str(&b, "app", c->exe);
    int n = c->types ? (int)ask(c->types, CB_GETCOUNT, 0, 0) : 0;
    put_num(&b, "index", n ? ask(c->types, CB_GETCURSEL, 0, 0) + 1 : 0);
    puts_(&b, ",\"types\":[");
    for (int i = 0; i < n && i < 500; i++) {
        wchar_t *w = combo_text(c->types, i), *p = w ? pattern_of(w) : NULL;
        puts_(&b, i ? ",[" : "[");
        put_text(&b, w);
        puts_(&b, ",");
        put_text(&b, p);
        puts_(&b, "]");
        free(p);
        free(w);
    }
    puts_(&b, "]");
    put_extras(c, &b);
    puts_(&b, "}");
    helper_log("dialog %p: %s%s%s, %d types, %d controls", (void *)c->dlg, c->save ? "save" : c->folder ? "folder" : "open",
               c->many ? " several" : "", c->dui ? "" : " (old layout)", n, c->n_extra - (c->types && c->save && c->dui));
    free(title);
    free(ok);
    free(name);
    return send_buf(c->pipe, &b);
}

static bool answer(Catch *c, const JsonNode *m, int r) {
    Buf b = { 0 };
    puts_(&b, "{\"type\":\"answer\"");
    put_num(&b, "id", (long long)json_get_num(m, "id", 0));
    put_num(&b, "r", r);
    puts_(&b, "}");
    return send_buf(c->pipe, &b);
}

/* ---- the answer to the app: the hidden dialog gets the path and OK ------------------------------------------------------ */

static bool gone(HWND dlg) { return !IsWindow(dlg) || !IsWindowVisible(dlg); }

/* A window that the user can use, and that is not only a list or a tip of a control. */
static bool is_window_for_user(HWND h) {
    RECT r;
    if (!IsWindowVisible(h) || !IsWindowEnabled(h) || !GetWindowRect(h, &r) || IsRectEmpty(&r)) return false;
    if (GetWindowLongPtrW(h, GWL_EXSTYLE) & WS_EX_NOACTIVATE) return false;
    return !class_is(h, L"Auto-Suggest Dropdown") && !class_is(h, L"ComboLBox") && !class_is(h, L"tooltips_class32");
}

static BOOL CALLBACK each_before(HWND h, LPARAM lp) {
    Catch *c = (Catch *)lp;
    if (c->n_before < (int)ARRAYSIZE(c->before) && IsWindowVisible(h)) c->before[c->n_before++] = h;
    return TRUE;
}
/* Remembers the windows of the app, so that popup_of finds the new ones. */
static void note_windows(Catch *c) {
    c->n_before = 0;
    EnumThreadWindows(GetWindowThreadProcessId(c->dlg, NULL), each_before, (LPARAM)c);
}

typedef struct FindPopup { Catch *c; HWND found; } FindPopup;
static BOOL CALLBACK each_popup(HWND h, LPARAM lp) {
    FindPopup *f = (FindPopup *)lp;
    if (h == f->c->dlg || !is_window_for_user(h)) return TRUE;
    for (int i = 0; i < f->c->n_before; i++) if (f->c->before[i] == h) return TRUE;
    f->found = h;
    return FALSE;
}
/* A question or a message of the app or of Windows about the dialog. Its owner is often the dialog, but not always. */
static HWND popup_of(Catch *c) {
    FindPopup f = { c, NULL };
    EnumThreadWindows(GetWindowThreadProcessId(c->dlg, NULL), each_popup, (LPARAM)&f);
    return f.found;
}

/* True for the question of Windows to replace the file. Its title has a fixed number in comdlg32.dll. In the old layout it is a
 * message box with the title of the dialog, Yes and No, and the full path in its text. */
static bool is_confirm(Catch *c, HWND h, const wchar_t *path) {
    wchar_t title[300], have[300];
    if (!class_is(h, L"#32770") || !GetWindowTextW(h, have, 300)) return false;
    if (system_text(TEXT_CONFIRM, title, 300) && !wcscmp(title, have)) return true;
    if (c->dui || !GetWindowTextW(c->dlg, title, 300) || wcscmp(title, have)) return false;
    if (!GetDlgItem(h, IDYES) || !GetDlgItem(h, IDNO) || GetDlgItem(h, IDCANCEL)) return false;
    wchar_t *text = text_of(GetDlgItem(h, 0xFFFF));
    bool same = text && StrStrIW(text, path);
    free(text);
    return same;
}

/* Several windows can be in the way, so OK goes to the dialog and not to the keyboard. Sent and not posted: the next message to
 * the dialog waits until it has read this one. */
static void press(HWND dlg, int id) {
    SendNotifyMessageW(dlg, WM_COMMAND, MAKEWPARAM(id, BN_CLICKED), (LPARAM)GetDlgItem(dlg, id));
}

static bool shows_folder(Catch *c, const wchar_t *path) {
    wchar_t now[2048];
    if (!folder_of_dialog(c, now, 2048)) return false;
    size_t a = wcslen(now), b = wcslen(path);
    while (a > 3 && now[a - 1] == L'\\') a--;
    while (b > 3 && path[b - 1] == L'\\') b--;
    return a == b && !_wcsnicmp(now, path, a);
}

/* Presses OK and waits for the end of the dialog. 1: the app has its answer. 0: the app or Windows refused the name.
 * -1: the user must continue in the Windows dialog. */
static int press_ok(Catch *c, const wchar_t *path, bool replace) {
    HWND told = NULL;
    bool was_told = false, agreed = false;
    int steps = 1;
    note_windows(c);
    press(c->dlg, IDOK);
    ULONGLONG at = GetTickCount64();
    for (;;) {
        Sleep(10);
        if (gone(c->dlg)) return 1;
        if (stopping) return -1;
        HWND p = popup_of(c);
        ULONGLONG now = GetTickCount64();
        if (p) {
            if (p == told && agreed && now - at > 1000) {   /* it did not take the answer: the user gives it */
                agreed = false;
                was_told = true;
                helper_front(p);
            }
            if (p == told && agreed) continue;
            at = now;
            if (p == told) continue;   /* the user reads it */
            told = p;
            if (replace && is_confirm(c, p, path)) {   /* the user agreed in the picker */
                replace = false;
                agreed = true;
                if (GetDlgItem(p, IDYES)) press(p, IDYES);
                else PostMessageW(p, TDM_CLICK_BUTTON, IDYES, 0);
                continue;
            }
            was_told = true;
            agreed = false;
            helper_front(p);
            continue;
        }
        if (was_told) {
            if (now - at > 300) { c->silent = 0; return 0; }
            continue;
        }
        /* The first OK only opens the folder. The second one selects it. */
        if (c->folder && steps < 3 && now - at > (steps == 1 ? 40u : 1000u) && (shows_folder(c, path) || now - at > 600)) {
            press(c->dlg, IDOK);
            steps++;
            at = now;
        }
        /* The dialog read OK before this message. When it is still there, the app refused the name and told nothing. The second
         * time, the user gets the Windows dialog, in case that the fault is here. The question to replace a file can come late,
         * because Windows looks at the file first, and a network can be slow. */
        DWORD_PTR r;
        DWORD wait = replace ? 10000 : c->folder ? 1500 : 700;
        if (now - at > wait && SendMessageTimeoutW(c->dlg, WM_NULL, 0, 0, SMTO_ABORTIFHUNG, 200, &r) && !popup_of(c) && !gone(c->dlg))
            return c->silent++ ? -1 : 0;
    }
}

static void choose(HWND combo, int i) {
    if (i < 0 || ask(combo, CB_GETCURSEL, 0, 0) == i) return;
    ask(combo, CB_SETCURSEL, (WPARAM)i, 0);
    ask(GetAncestor(combo, GA_PARENT), WM_COMMAND, MAKEWPARAM(GetDlgCtrlID(combo), CBN_SELCHANGE), (LPARAM)combo);
}

static void apply_extras(Catch *c, const JsonNode *m) {
    const JsonNode *a = json_get(m, "controls");
    for (const JsonNode *p = a && a->type == JSON_ARRAY ? a->child : NULL; p; p = p->next) {
        int i = (int)json_get_num(p, "id", 0) - 1;
        double sel = json_get_num(p, "selected", 0);
        int k = sel > 0 && sel <= 100000 ? (int)sel - 1 : -1;
        if (i < 0 || i >= c->n_extra) continue;
        Extra *e = &c->extra[i];
        if (e->kind == EX_COMBO) choose(e->h, k);
        else if (e->kind == EX_RADIO) {
            if (k >= 0 && k < c->n_extra && c->extra[k].first == e->h && ask(c->extra[k].h, BM_GETCHECK, 0, 0) != BST_CHECKED)
                ask(c->extra[k].h, BM_CLICK, 0, 0);
        } else if (e->kind == EX_CHECK) {
            if ((ask(e->h, BM_GETCHECK, 0, 0) == BST_CHECKED) != (json_get_num(p, "on", 0) != 0)) ask(e->h, BM_CLICK, 0, 0);
        } else if (e->kind == EX_EDIT) {
            wchar_t *w = from_u8(json_get_str(p, "text")), *old = text_of(e->h);
            if (w && old && wcscmp(w, old)) ask(e->h, WM_SETTEXT, 0, (LPARAM)w);
            free(old);
            free(w);
        }
    }
}

/* The paths of a message as the text of the name box: one path, or each one in quotes. first: the first path. */
static wchar_t *names_text(const JsonNode *m, wchar_t **first) {
    const JsonNode *a = json_get(m, "paths");
    int n = a && a->type == JSON_ARRAY ? a->count : 0;
    size_t len = 1;
    for (const JsonNode *p = n ? a->child : NULL; p; p = p->next) len += (json_str(p) ? strlen(json_str(p)) : 0) + 3;
    wchar_t *t = calloc(len, sizeof *t);
    size_t k = 0;
    *first = NULL;
    for (const JsonNode *p = t && n ? a->child : NULL; p; p = p->next) {
        wchar_t *w = from_u8(json_str(p)), *s = w;
        if (s && !wcsncmp(s, L"\\\\?\\", 4)) s = wcsncmp(s + 4, L"UNC\\", 4) ? s + 4 : NULL;   /* the dialog does not know this form */
        if (!s || !s[0]) { free(w); free(t); free(*first); *first = NULL; return NULL; }
        if (!*first) *first = _wcsdup(s);
        k += (size_t)swprintf(t + k, len - k, n > 1 ? (k ? L" \"%ls\"" : L"\"%ls\"") : L"%ls", s);
        free(w);
    }
    if (!k) { free(t); return NULL; }
    return t;
}

/* 1, 0 or -1, as press_ok. */
static int give_answer(Catch *c, const JsonNode *m) {
    wchar_t *first, *text = names_text(m, &first);
    int r = -1;
    if (text && first) {
        EnableWindow(c->dlg, TRUE);
        apply_extras(c, m);
        if (c->types) choose(c->types, (int)json_get_num(m, "index", 0) - 1);   /* before the name: a type can change the name */
        ask(c->edit, WM_SETTEXT, 0, (LPARAM)text);
        wchar_t *now = text_of(c->edit);
        bool same = now && !wcscmp(now, text);
        bool replace = c->asked && !_wcsicmp(c->asked, first) && GetFileAttributesW(first) != INVALID_FILE_ATTRIBUTES;
        free(now);
        if (same) r = press_ok(c, first, replace);
        else helper_log("dialog %p: the name box did not take the name", (void *)c->dlg);
        if (r == 0) EnableWindow(c->dlg, FALSE);
    }
    free(first);
    free(text);
    return r;
}

/* ---- one dialog ---------------------------------------------------------------------------------------------------------- */

typedef struct FindMain { DWORD pid; HWND found; } FindMain;
static BOOL CALLBACK each_main(HWND h, LPARAM lp) {
    FindMain *f = (FindMain *)lp;
    DWORD pid = 0;
    GetWindowThreadProcessId(h, &pid);
    if (pid != f->pid || !IsWindowVisible(h) || !(GetWindowLongPtrW(h, GWL_STYLE) & WS_THICKFRAME)) return TRUE;
    f->found = h;
    return FALSE;
}

/* The picker comes to the front only when the user is still in the app. */
static void picker_front(Catch *c, DWORD pid) {
    FindMain f = { pid, NULL };
    HWND now = GetForegroundWindow();
    DWORD a = 0, b = 0;
    if (now) GetWindowThreadProcessId(now, &a);
    GetWindowThreadProcessId(c->dlg, &b);
    EnumWindows(each_main, (LPARAM)&f);
    if (f.found && (!now || a == b || a == pid)) helper_front(f.found);
}

static End one_message(Catch *c, const JsonNode *m, DWORD pid, bool *ready) {
    const char *t = json_get_str(m, "type");
    int r = 1;
    if (!t || !strcmp(t, "text")) return END_NONE;
    if (!strcmp(t, "ready")) { *ready = true; picker_front(c, pid); return END_NONE; }
    if (!strcmp(t, "cancel")) return END_CANCEL;
    if (!strcmp(t, "overwrite")) {
        free(c->asked);
        c->asked = from_u8(json_str(json_at(json_get(m, "paths"), 0)));
        r = 0;   /* the picker asks the user */
    } else if (!strcmp(t, "accept")) {
        r = give_answer(c, m);
        if (r < 0) return END_BROKEN;
        if (r == 1) { answer(c, m, 1); return END_OK; }
    } else if (!strcmp(t, "ctl_button")) {
        int i = (int)json_get_num(m, "ctl", 0) - 1;
        if (i >= 0 && i < c->n_extra && c->extra[i].kind == EX_BUTTON) {
            EnableWindow(c->dlg, TRUE);
            apply_extras(c, m);
            note_windows(c);
            SendNotifyMessageW(c->extra[i].h, BM_CLICK, 0, 0);
            Sleep(150);
            HWND p = popup_of(c);
            if (p) helper_front(p);
            while (p && IsWindow(p) && IsWindowVisible(p) && !stopping) Sleep(50);
            if (gone(c->dlg)) return END_GONE;
            EnableWindow(c->dlg, FALSE);
        }
    }
    return answer(c, m, r) ? END_NONE : END_BROKEN;
}

static bool read_more(Catch *c) {
    if (c->pending) return true;
    if (c->cap < c->have + 65536) {
        char *p = realloc(c->in, c->have + 131072);
        if (!p) return false;
        c->in = p;
        c->cap = c->have + 131072;
    }
    ResetEvent(c->ov.hEvent);
    if (!ReadFile(c->pipe, c->in + c->have, 65536, NULL, &c->ov) && GetLastError() != ERROR_IO_PENDING) return false;
    c->pending = true;
    return true;
}

static End talk(Catch *c, const PickerProc *pp) {
    DWORD pid = pp->pi.dwProcessId;
    ULONGLONG t0 = GetTickCount64(), ended = 0;
    bool ready = false;
    End end = END_NONE;
    while (end == END_NONE) {
        if (!read_more(c)) return END_BROKEN;
        DWORD w = WaitForSingleObject(c->ov.hEvent, 80);
        if (gone(c->dlg)) return END_GONE;   /* the app closed it, or a script answered it */
        if (c->silent) {   /* the app can tell something late */
            HWND p = popup_of(c);
            if (p && p != c->late) helper_front(p);
            c->late = p;
        }
        if (c->facts && !c->many && WaitForSingleObject(c->facts->done, 0) == WAIT_OBJECT_0 && c->facts->many) {
            Buf b = { 0 };
            c->many = true;
            puts_(&b, "{\"type\":\"state\"");
            put_num(&b, "options", options_of(c));
            puts_(&b, "}");
            helper_log("dialog %p: several files, after %llu ms", (void *)c->dlg, GetTickCount64() - t0);
            if (!send_buf(c->pipe, &b)) return END_BROKEN;
        }
        if (stopping || w == WAIT_FAILED || (!ready && GetTickCount64() - t0 > 12000)) return END_BROKEN;
        if (w != WAIT_OBJECT_0) {
            if (picker_ended(pp, &ended)) return END_BROKEN;
            continue;
        }
        DWORD got = 0;
        c->pending = false;
        if (!GetOverlappedResult(c->pipe, &c->ov, &got, FALSE) || !got) return END_BROKEN;
        c->have += got;
        while (end == END_NONE && c->have >= 4) {
            uint32_t len;
            memcpy(&len, c->in, 4);
            if (len > 64u << 20) return END_BROKEN;
            if (c->have < 4 + (size_t)len) break;
            JsonNode *m = json_parse(c->in + 4, len);
            c->have -= 4 + (size_t)len;
            memmove(c->in, c->in + 4 + len, c->have);
            bool was = ready;
            if (m) end = one_message(c, m, pid, &ready);
            if (ready && !was) helper_log("dialog %p: picker ready after %llu ms", (void *)c->dlg, GetTickCount64() - t0);
            json_free(m);
        }
    }
    return end;
}

/* Waits until it is clear what the new dialog is. True: a file dialog that Conqueror can take, now hidden. */
static bool take(Catch *c) {
    int64_t id = (int64_t)(intptr_t)c->dlg;
    ULONGLONG t0 = GetTickCount64();
    int shown = 0;
    while (!will_be_file_dialog(c->dlg) && !is_file_dialog(c->dlg)) {
        if (stopping || !IsWindow(c->dlg) || GetTickCount64() - t0 > MAKE_MS || (IsWindowVisible(c->dlg) && ++shown > 5)) return false;
        Sleep(5);
    }
    if (plat_window_hidden(id) || leave(c->dlg, c->exe, MAX_PATH * 2)) return false;
    if (!plat_window_hide_other(id)) {   /* an app of an administrator */
        helper_log("dialog %p stays with Windows", (void *)c->dlg);
        return false;
    }
    helper_log("dialog %p hidden%s after %llu ms", (void *)c->dlg, IsWindowVisible(c->dlg) ? "" : " early", GetTickCount64() - t0);
    return true;
}

static bool wait_shown(Catch *c) {
    ULONGLONG t0 = GetTickCount64();
    while (!IsWindowVisible(c->dlg)) {
        if (stopping || !IsWindow(c->dlg) || GetTickCount64() - t0 > SHOW_MS) return false;
        Sleep(5);
    }
    EnableWindow(c->dlg, FALSE);   /* keys and clicks must not reach a dialog that the user does not see */
    HWND owner = GetWindow(c->dlg, GW_OWNER);
    if (owner) owner = GetAncestor(owner, GA_ROOT);
    c->front = owner && IsWindowVisible(owner) ? owner : c->dlg;
    return true;
}

static End show_picker(Catch *c) {
    PickerProc pp;
    End end = END_BROKEN;
    if (!picker_spawn(picker_path, &pp)) return END_BROKEN;   /* it starts while the app gets its dialog ready */
    c->ov.hEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (!wait_shown(c)) end = END_GONE;
    else {
        ULONGLONG t0 = GetTickCount64(), t1, t2;
        bool ok = c->ov.hEvent && read_parts(c);
        t1 = GetTickCount64();
        ok = ok && (c->pipe = picker_connect(&pp)) != NULL;
        t2 = GetTickCount64();
        ok = ok && send_open(c);
        helper_log("dialog %p: parts %llu ms, pipe %llu ms, request %llu ms", (void *)c->dlg, t1 - t0, t2 - t1, GetTickCount64() - t2);
        if (ok) end = talk(c, &pp);
    }
    if (end == END_CANCEL) {
        EnableWindow(c->dlg, TRUE);
        press(c->dlg, IDCANCEL);
        for (int i = 0; i < 300 && !gone(c->dlg); i++) Sleep(10);
        if (!gone(c->dlg)) end = END_BROKEN;   /* the app does not let it close: the user must see it */
    }
    if (end == END_BROKEN) plat_window_give_back((int64_t)(intptr_t)c->dlg);   /* before the picker sees the end of the pipe */
    else if (c->front && IsWindow(c->front)) SetForegroundWindow(c->front);
    if (c->pending) {
        DWORD got;
        CancelIoEx(c->pipe, &c->ov);
        GetOverlappedResult(c->pipe, &c->ov, &got, TRUE);
    }
    if (c->pipe) CloseHandle(c->pipe);   /* the picker closes when its pipe breaks */
    if (c->ov.hEvent) CloseHandle(c->ov.hEvent);
    if (end == END_BROKEN || !c->pipe) TerminateProcess(pp.pi.hProcess, 3);
    CloseHandle(pp.pi.hThread);
    CloseHandle(pp.pi.hProcess);
    facts_drop(c->facts);
    free(c->in);
    free(c->asked);
    return end;
}

static int fault_filter(DWORD code) {
    return code == EXCEPTION_ACCESS_VIOLATION || code == EXCEPTION_IN_PAGE_ERROR ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH;
}

static unsigned __stdcall run_catch(void *arg) {
    static const char *const words[] = { "none", "ok", "cancel", "gone", "windows" };
    Catch *c = arg;
    HWND dlg = c->dlg;
    End end = END_BROKEN;
    CoInitializeEx(NULL, COINIT_MULTITHREADED);
    if (take(c)) {
        __try {
            end = show_picker(c);
        } __except (fault_filter(GetExceptionCode())) {
            helper_log("dialog %p: fault", (void *)dlg);
            end = END_BROKEN;
        }
        plat_window_give_back((int64_t)(intptr_t)dlg);
        if (end == END_BROKEN && !gone(dlg)) helper_front(dlg);
        helper_log("dialog %p: %s", (void *)dlg, words[end]);
        if (!stopping && (end == END_OK || end == END_CANCEL || end == END_BROKEN)) app_result(c->exe, end == END_BROKEN);
    }
    free(c);
    CoUninitialize();
    for (size_t i = 0; i < ARRAYSIZE(busy); i++) InterlockedCompareExchangePointer((PVOID volatile *)&busy[i], NULL, dlg);
    InterlockedDecrement(&running);
    return 0;
}

/* ---- the events -------------------------------------------------------------------------------------------------------------- */

/* A window of the class of dialogs is new, or shows. Its thread finds out what it is. This function runs for each new window on the
 * desktop, so it must be quick, and it must not wait for an app. */
static void CALLBACK on_window(HWINEVENTHOOK hook, DWORD event, HWND h, LONG obj, LONG child, DWORD thread, DWORD time) {
    (void)hook; (void)event; (void)thread; (void)time;
    if (obj != OBJID_WINDOW || child != CHILDID_SELF || !class_is(h, L"#32770") || GetAncestor(h, GA_ROOT) != h) return;
    if (plat_window_hidden((int64_t)(intptr_t)h)) return;
    size_t at = 0;
    for (size_t i = 0; i < ARRAYSIZE(busy); i++) if (busy[i] == h) return;
    while (at < ARRAYSIZE(busy) && busy[at]) at++;
    Catch *c = at < ARRAYSIZE(busy) ? calloc(1, sizeof *c) : NULL;
    if (!c) return;
    c->dlg = h;
    busy[at] = h;
    InterlockedIncrement(&running);
    uintptr_t t = _beginthreadex(NULL, 0, run_catch, c, 0, NULL);
    if (t) { CloseHandle((HANDLE)t); return; }
    InterlockedDecrement(&running);
    busy[at] = NULL;
    free(c);
}

/* A helper that ended without a warning can leave a hidden dialog. */
static BOOL CALLBACK each_lost(HWND h, LPARAM lp) {
    (void)lp;
    if (plat_window_hidden((int64_t)(intptr_t)h) == 1) {
        helper_log("dialog %p was hidden: visible again", (void *)h);
        plat_window_give_back((int64_t)(intptr_t)h);
    }
    return TRUE;
}

void catch_start(const wchar_t *dir) {
    if (hook_make) return;
    swprintf(picker_path, MAX_PATH * 2, L"%lsConqueror.exe", dir);
    if (GetFileAttributesW(picker_path) == INVALID_FILE_ATTRIBUTES) { helper_log("no picker"); return; }
    stopping = 0;
    EnumWindows(each_lost, 0);
    hook_make = SetWinEventHook(EVENT_OBJECT_CREATE, EVENT_OBJECT_CREATE, NULL, on_window, 0, 0, WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
    hook_show = SetWinEventHook(EVENT_OBJECT_SHOW, EVENT_OBJECT_SHOW, NULL, on_window, 0, 0, WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
    helper_log("dialogs: on %d %d", hook_make != NULL, hook_show != NULL);
}

void catch_stop(void) {
    if (!hook_make) return;
    UnhookWinEvent(hook_make);
    if (hook_show) UnhookWinEvent(hook_show);
    hook_make = hook_show = NULL;
    InterlockedExchange(&stopping, 1);
    for (int i = 0; i < 300 && running; i++) Sleep(10);
    helper_log("dialogs: off");
}
