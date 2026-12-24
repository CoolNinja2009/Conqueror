/* A native app for tools/test_dialogs.ps1: it shows one Open or Save dialog of Windows in the usual way (CoCreateInstance
 * or GetOpenFileName) and prints the result.
 *   dialog_host folder|controls|legacy|legacy-save|flags|foreign <folder>  */
#define COBJMACROS
#include <windows.h>
#include <commdlg.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <stdbool.h>
#include <stdio.h>
#include <wchar.h>

static void show_item(IShellItem *it) {
    LPWSTR p = NULL;
    if (it && SUCCEEDED(IShellItem_GetDisplayName(it, SIGDN_FILESYSPATH, &p))) wprintf(L" %ls", p);
    CoTaskMemFree(p);
}

int wmain(int argc, wchar_t **argv) {
    if (argc < 3) return 2;
    const wchar_t *mode = argv[1], *dir = argv[2];
    CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    if (!wcsncmp(mode, L"legacy", 6)) {
        wchar_t file[4096] = L"";
        OPENFILENAMEW o = { sizeof o };
        bool save = mode[6] != 0;
        o.lpstrFilter = L"Text\0*.txt\0All\0*.*\0";
        o.lpstrFile = file;
        o.nMaxFile = 4096;
        o.lpstrInitialDir = dir;
        o.lpstrDefExt = L"txt";
        o.Flags = OFN_EXPLORER | (save ? OFN_OVERWRITEPROMPT : OFN_FILEMUSTEXIST);
        BOOL ok = save ? GetSaveFileNameW(&o) : GetOpenFileNameW(&o);
        wprintf(L"%ls %ls", ok ? L"OK" : L"Cancel", ok ? file : L"");
        return 0;
    }
    bool save = !wcscmp(mode, L"controls");
    IFileDialog *d = NULL;
    HRESULT hr = CoCreateInstance(save ? &CLSID_FileSaveDialog : &CLSID_FileOpenDialog, NULL, CLSCTX_INPROC_SERVER, &IID_IFileDialog, (void **)&d);
    if (FAILED(hr)) { wprintf(L"no dialog 0x%08lx", hr); return 1; }
    IShellItem *folder = NULL;
    SHCreateItemFromParsingName(dir, NULL, &IID_IShellItem, (void **)&folder);
    if (folder) IFileDialog_SetFolder(d, folder);
    FILEOPENDIALOGOPTIONS o;
    IFileDialog_GetOptions(d, &o);
    IFileDialogCustomize *c = NULL;
    if (!wcscmp(mode, L"folder")) {
        IFileDialog_SetOptions(d, o | FOS_PICKFOLDERS);
        IFileDialog_SetTitle(d, L"Choose the output folder");
        IFileDialog_SetOkButtonLabel(d, L"&Use this folder");
    } else if (save) {
        COMDLG_FILTERSPEC t[3] = { { L"Web page (*.html)", L"*.html;*.htm" }, { L"Text (*.txt)", L"*.txt" }, { L"All files", L"*.*" } };
        IFileDialog_SetFileTypes(d, 3, t);
        IFileDialog_SetDefaultExtension(d, L"html");
        IFileDialog_SetFileName(d, L"report");
        IFileDialog_QueryInterface(d, &IID_IFileDialogCustomize, (void **)&c);
        IFileDialogCustomize_StartVisualGroup(c, 100, L"&Encoding:");
        IFileDialogCustomize_AddComboBox(c, 1);
        IFileDialogCustomize_AddControlItem(c, 1, 11, L"UTF-8");
        IFileDialogCustomize_AddControlItem(c, 1, 12, L"UTF-16");
        IFileDialogCustomize_SetSelectedControlItem(c, 1, 11);
        IFileDialogCustomize_EndVisualGroup(c);
        IFileDialogCustomize_StartVisualGroup(c, 101, L"Save:");
        IFileDialogCustomize_AddRadioButtonList(c, 2);
        IFileDialogCustomize_AddControlItem(c, 2, 21, L"Entire page");
        IFileDialogCustomize_AddControlItem(c, 2, 22, L"Selection");
        IFileDialogCustomize_SetSelectedControlItem(c, 2, 22);
        IFileDialogCustomize_EndVisualGroup(c);
        IFileDialogCustomize_AddCheckButton(c, 3, L"&Keep a backup", TRUE);
        IFileDialogCustomize_AddText(c, 4, L"Author");
        IFileDialogCustomize_AddEditBox(c, 5, L"me");
        IFileDialogCustomize_AddPushButton(c, 6, L"Page set&up...");
    } else if (!wcscmp(mode, L"flags")) {   /* a file that does not exist is good here */
        IFileDialog_SetOptions(d, o & ~(FILEOPENDIALOGOPTIONS)FOS_FILEMUSTEXIST);
    } else if (!wcscmp(mode, L"foreign")) {   /* the dialog DLL cannot follow this call */
        IFileDialog2 *d2 = NULL;
        if (SUCCEEDED(IFileDialog_QueryInterface(d, &IID_IFileDialog2, (void **)&d2))) {
            IFileDialog2_SetNavigationRoot(d2, folder);
            IFileDialog2_Release(d2);
        }
    }
    hr = IFileDialog_Show(d, NULL);
    wprintf(L"%ls", hr == S_OK ? L"OK" : hr == HRESULT_FROM_WIN32(ERROR_CANCELLED) ? L"Cancel" : L"error");
    IShellItem *it = NULL;
    if (hr == S_OK && SUCCEEDED(IFileDialog_GetResult(d, &it))) { show_item(it); IShellItem_Release(it); }
    if (c) {
        DWORD a = 0, b = 0;
        BOOL on = FALSE;
        LPWSTR text = NULL;
        IFileDialogCustomize_GetSelectedControlItem(c, 1, &a);
        IFileDialogCustomize_GetSelectedControlItem(c, 2, &b);
        IFileDialogCustomize_GetCheckButtonState(c, 3, &on);
        IFileDialogCustomize_GetEditBoxText(c, 5, &text);
        wprintf(L" %lu %lu %d %ls", a, b, on, text ? text : L"-");
        CoTaskMemFree(text);
        IFileDialogCustomize_Release(c);
    }
    if (folder) IShellItem_Release(folder);
    IFileDialog_Release(d);
    CoUninitialize();
    return 0;
}
