# Milestone 18: Conqueror as the Open and Save dialog (design)

Owner request, 2026-12-19. Spec section: "Open and Save dialogs of other apps". Tasks: TASKS.md, milestone 18.
This milestone comes last, after the macOS port (milestone 17), so that one design covers Windows and macOS.

## 1. Intent

Conqueror replaces File Explorer. When an app asks the user for a file or a folder (Save, Open, Open several
files, Select folder), the user must see Conqueror and not the Windows dialog. The user then has pins, Recent,
search, tags and the other Conqueror tools also when another app asks for a file.

### Goals

- On Windows, Conqueror shows its own picker for the Open and Save dialogs of other apps: Save, Open file,
  Open several files and Select folder.
- The picker offers all that the Windows dialog offers (section 6), with the Conqueror look in both appearances.
- The app gets the same result that it gets from the Windows dialog: the same items, the same type index, the
  same events and the same error codes.
- On macOS, Conqueror gives as much as macOS permits (section 9).

### Non-goals

- Apps that Windows does not route through the COM classes of the dialogs (section 3.2) keep the Windows dialog.
  Conqueror does not inject code and does not hook functions in other processes. Ctrl+G (the dialog jump of
  milestone 14) stays for these apps.
- Apps that run as administrator keep the Windows dialog. COM does not read `HKCU` classes in elevated processes,
  and a machine-wide (`HKLM`) registration is not part of this milestone.
- Tabs and split panes in the picker. A picker is one folder view.

### Anti-goals (a failure, also if the picker works)

- An app loses its Open or Save dialog. Each failure of Conqueror must end in the Windows dialog with the same
  settings, never in an error or a crash of the app.
- An app crashes or hangs because of the Conqueror DLL.
- The setting leaves a registration that points to a missing DLL (rustyfiles issue 82, section 2).
- The user cannot turn the feature off in one click, or an uninstall leaves the registration.

## 2. Prior art

- Directory Opus and Files do not replace these dialogs. Directory Opus only adds a folder jump to them.
- Filex (pull request 35 of NayanVR/Filex, merged 2026-10-28) replaces them per user with an in-process COM shim,
  `filex_dialog_shim.dll`. Its findings are the base of this design:
  - The shim wraps the real dialog, which it makes from the class factory of `comdlg32.dll`, because the registry
    sends `CoCreateInstance` back to the shim. All calls go to the real dialog. Only `Show` is different.
  - Caught: WinForms, WPF, Chrome (also the file upload of a web page). Not caught: apps that call
    `GetOpenFileName` or `GetSaveFileName`, Windows 11 Notepad (a packaged app), 32-bit apps (no x86 build),
    elevated apps. Office and VS Code were not tried.
  - Bugs that they found: WPF needs `IOleWindow` on the dialog in `OnFileOk`; `OnFileOk` that returns `E_NOTIMPL`
    means "accept" (Chrome); `\\?\` paths fail in the app, so remove the prefix; a save target that does not exist
    needs a bind context with `STGM_CREATE`.
  - Median time to the picker: 339 ms (the Windows dialog: 478 ms). Cold: 1018 ms (707 ms).
- rustyfiles issue 82 (closed 2026-12-03): the `HKCU` registration pointed to a DLL that an update deleted. All
  Open and Save dialogs of the user failed, and After Effects crashed. Their fix: never delete the registered
  DLL, register under a lock, and at start repair or remove a registration whose DLL is missing.

## 3. Approaches

Three approaches were examined. The owner chose approach A on 2026-12-19.

| Approach | What it is | Trade-off |
|---|---|---|
| A. Full replacement (chosen) | A per-user COM registration of `CLSID_FileOpenDialog` and `CLSID_FileSaveDialog` loads a small Conqueror DLL in each app. The DLL wraps the real dialog and asks a Conqueror picker for the result. | The look and the tools of Conqueror. The DLL runs in other apps, so it must be very safe. Not all apps are caught. |
| B. Panel next to the dialog | The Windows dialog stays. Conqueror attaches a panel with pins, Recent and its open folders. A click moves the dialog. | No code in other apps. It is not a replacement. It is the macOS form (section 9). |
| C. Folder jump only | Ctrl+G, as in milestone 14. | Already done. Too small. |

### 3.1 The class IDs

| Class | CLSID | Real server |
|---|---|---|
| `FileOpenDialog` | `{DC1C5A9C-E88A-4dde-A5A1-60F82A20AEF7}` | the `InprocServer32` value under `HKLM\Software\Classes\CLSID\{...}` |
| `FileSaveDialog` | `{C0B4E2F3-BA21-4773-8DBA-335EC946EB8B}` | the same |

The DLL reads the real server path and its `ThreadingModel` from `HKLM` (the 32-bit view for the x86 DLL). It
does not use a fixed path.

### 3.2 Which apps the picker catches (to confirm in step 1)

| App kind | Expected | Reason |
|---|---|---|
| 64-bit, not elevated, `CoCreateInstance` of the dialog (WinForms, WPF, Chromium, Electron, Qt, most new apps) | Caught | `HKCU` classes come before `HKLM` |
| 32-bit of the same kind | Caught | A second, x86 DLL in the 32-bit registry view |
| `GetOpenFileName`, `GetSaveFileName` | Not caught | `comdlg32` makes the dialog without the registry |
| Packaged apps (MSIX, for example Notepad) | Not caught (Filex) | To confirm. The packaged app can see a different classes view |
| Elevated apps | Not caught | COM ignores `HKCU` classes for them |
| Office | Unknown | To confirm |

## 4. Parts of the solution on Windows

```
App process                         Conqueror processes
+-----------------------------+     +-------------------------------+
| app -> CoCreateInstance     |     | ConquerorOpen.exe --background|
|   -> ConquerorDialog.dll    |pipe |  keeps one warm picker ready  |
|      proxy object --------------->| Conqueror.exe --picker        |
|      real dialog (comdlg32) |     |  the picker window (Bare)     |
+-----------------------------+     +-------------------------------+
```

1. **`ConquerorDialog.dll`** (x64) and **`ConquerorDialog32.dll`** (x86). Source: `src/plat/win/apps/dialog_shim.c`.
   It is C with no Bare, no SQLite and no CRT state that it shares with the app. It exports
   `DllGetClassObject` and `DllCanUnloadNow` only. Registration is not in the DLL (no `DllRegisterServer`).
2. **The picker.** `Conqueror.exe --picker` is a separate process for each dialog, so an app that hangs cannot hang
   the main Conqueror windows. (A window that another process owns attaches the input queues of the two threads.)
   The model is in `src/picker.c` (no Bare, no Win32: the request, the filter rules, the name checks, the result).
   The UI is in `src/ui_picker.c`. It uses the file list, the sidebar, the address bar, search and the shell menu
   of Conqueror.
3. **The warm picker.** `ConquerorOpen.exe --background` (milestone 14) starts one hidden picker process ahead of
   time while the setting is on. The DLL takes that process. The helper then starts the next one. Without a
   ready picker, the DLL starts `Conqueror.exe --picker` itself.
4. **The protocol** between the DLL and the picker: `docs/notes/dialog-protocol.md` (section 7).
5. **The setting and the registration**: in `ConquerorOpen.exe` and `src/plat/win/fm.c`, as for the default file
   manager (section 8).

## 5. The DLL

### 5.1 The proxy object

- `DllGetClassObject` for one of the two CLSIDs returns a class factory. `CreateInstance` loads the real server
  (section 3.1) with `LoadLibraryEx` and a full path, calls its `DllGetClassObject` and makes the real dialog.
  Then it makes the proxy around it. If any of this fails, `CreateInstance` returns the error, as the real class
  does.
- The proxy implements all the interfaces of the real dialog that Windows documents: `IFileDialog`,
  `IFileOpenDialog`, `IFileSaveDialog`, `IFileDialog2`, `IFileDialogCustomize`, `IObjectWithSite`, `IOleWindow`
  and `IModalWindow`. Each method first goes to the real dialog, and the proxy keeps a copy of the state (title,
  labels, options, filters, file name, folders, places, controls, properties, event sinks).
- An interface that is not in this list: the proxy gives the pointer of the real dialog, and marks the dialog as
  "foreign". A foreign dialog uses the Windows dialog in `Show`, because the app can change it behind the proxy.
  The trace (section 5.5) records the IID, so that a later version can add it.
- The proxy does not unload the real server while a dialog exists. `DllCanUnloadNow` returns `S_FALSE` while an
  object or a lock exists.

### 5.2 `Show`

1. Decide if the picker can serve this dialog (section 5.3). If not, call `Show` of the real dialog.
2. Get a picker: take the warm picker from the helper, or start `Conqueror.exe --picker`. If no picker answers in
   1.5 s (a value to tune), call `Show` of the real dialog.
3. Send the request (section 7). Disable the owner window, as a modal dialog does. Pump the messages of the
   calling thread. Keep a `WM_QUIT` and post it again after the pick.
4. Answer the events of the picker on the calling thread (section 5.4).
5. At the result: put the result in the state of the proxy, enable the owner, give it the focus, and return
   `S_OK`. At Cancel: return `HRESULT_FROM_WIN32(ERROR_CANCELLED)`.
6. If the pipe breaks or the picker sends an error before a result, call `Show` of the real dialog with the same
   state. The app then gets the Windows dialog, not an error.
7. Results: `GetResult`, `GetResults`, `GetFileName`, `GetFolder`, `GetFileTypeIndex` and `GetCurrentSelection`
   come from the state. Make the shell items from paths without the `\\?\` prefix. For a save target that does
   not exist, use a bind context with `STGM_CREATE`.

### 5.3 When the Windows dialog stays

- The setting is off, the app is on the exclusion list (section 8.3), or the environment value
  `CONQUEROR_NO_DIALOG=1` is set.
- The dialog is foreign (section 5.1).
- The app asked for items that Conqueror cannot show: `FOS_ALLNONSTORAGEITEMS` with a start folder outside the
  file system, or a navigation root that Conqueror cannot show.
- Any internal error of the DLL.

`IFileDialogCustomize` controls, `IShellItemFilter` and `SetCollectedProperties` do **not** send the dialog to
Windows. The picker shows them (section 6).

### 5.4 Events from the picker to the app

The picker sends events. The DLL calls the sinks of the app on the thread that called `Show`, and sends the
answer back. While an event runs, the app can call any method of the proxy, for example `SetFileName`,
`GetCurrentSelection` or `SetControlState`. The proxy answers from its state and sends each change to the
picker.

| Event | Answer to the picker |
|---|---|
| `OnFolderChanging` | An error result stops the folder change |
| `OnFolderChange`, `OnSelectionChange`, `OnTypeChange` | None |
| `OnFileOk` | `S_OK` or `E_NOTIMPL`: accept. `S_FALSE` or other errors: stay open |
| `OnOverwrite`, `OnShareViolation` | The `FDE_*_RESPONSE` value |
| `IFileDialogControlEvents` (item selected, button clicked, check button toggled, control activating) | None |
| `IShellItemFilter::IncludeItem` | Include or not. The picker asks in batches of up to 256 items |

`OnFileOk` and the events of `IOleWindow` callers (WPF) need `IOleWindow::GetWindow` to return the owner window.

### 5.5 Safety of the DLL

- Each exported function and each method catches all faults (`__try` and `__except`) and goes to the Windows
  dialog. A fault never goes back to the app.
- The DLL makes no thread that stays after `Show`, holds no lock during a call to the app, and loads no other
  Conqueror DLL.
- `CONQUEROR_DIALOG_TRACE=<file>` logs each call, each IID and each fallback with its reason.
- A test program (`tests/test_dialog_shim.c`) loads the DLL directly with `LoadLibrary` and drives it without a
  registration.

## 6. The picker

The picker is one Conqueror window over the window of the app, owned by it and centred on it. It follows the
appearance, the theme, the accent colour, reduced motion and high contrast. The words come from
`docs/notes/m18-dialogs-wording.md`.

```
+--------------------------------------------------------------------------+
| Save As - <app title>                                              [x]   |
| [<] [>] [^] [C:\Users\me\Documents > Reports        ]  [Search       ]   |
+--------------+-----------------------------------------------------------+
| Home         | Name                 Date modified        Type    Size    |
| Recent  >    | Q3.xlsx              2026-12-18 10:02     Excel   21 KB   |
| Pins         | Q4 draft.xlsx        2026-12-19 09:40     Excel   18 KB   |
| <app places> |                                                           |
| This PC      |                                                           |
| Network      |                                          [preview pane]   |
+--------------+-----------------------------------------------------------+
| File name:     [Q4 final                          ]                      |
| Save as type:  [Excel Workbook (*.xlsx)          v]                      |
| Authors: [me]   Tags: [Add a tag]                  <app controls>        |
| [Hide folders]                                  [Save]  [Cancel]         |
+--------------------------------------------------------------------------+
```

### 6.1 What the picker offers (the Windows dialog has all of these)

- **Navigation:** the sidebar (Home, Recent, pins, This PC, drives, Network, and the places that the app adds with
  `AddPlace`, at the top or the bottom as the app asks), Back, Forward, Up, Refresh, the breadcrumb address bar
  that also takes typed paths and `%VARS%`, and search (the Conqueror query syntax).
- **Views:** the layouts and icon sizes of Conqueror, sort and group, thumbnails and video posters, the preview
  pane and a details pane, hidden files (and `FOS_FORCESHOWHIDDEN`), cloud marks, tags and colour labels.
- **File actions:** New folder, Rename, Delete, Cut, Copy, Paste, the Conqueror and the Windows shell menu,
  Properties, and drag and drop. Ctrl+Z undoes them, as in the main window.
- **The file name box:** autocomplete of names in the folder; a typed folder path opens that folder; a pattern
  with `*` or `?` filters the list; a typed full path is the result.
- **The type list:** the filters of the app (`SetFileTypes`, `SetFileTypeIndex`). On Save, the picker adds the
  default extension (`SetDefaultExtension`, or the first extension of the type) when the name has no known
  extension, and changes the extension when the user changes the type, as Windows does.
- **The buttons:** the OK label of the app (`SetOkButtonLabel`), the drop-down menu of the Open button
  (`EnableOpenDropDown`, for example "Open as read-only"), the Cancel label (`SetCancelButtonLabel`), and
  "Hide folders" on Save (the small form of the Save dialog).
- **Several items:** multi-select with `FOS_ALLOWMULTISELECT`. **Folders:** "Select folder" with
  `FOS_PICKFOLDERS`; Enter with no selection takes the open folder.
- **Prompts:** the overwrite prompt (`FOS_OVERWRITEPROMPT`), the create prompt (`FOS_CREATEPROMPT`), "file must
  exist" and "path must exist", read-only targets (`FOS_NOREADONLYRETURN`), and the share violation prompt
  (`FOS_SHAREAWARE`). Each prompt is a Conqueror sheet in the picker.
- **Properties on Save:** the fields of `SetCollectedProperties` (for example Authors, Tags, Title), filled from
  `SetProperties`. `GetProperties` and `ApplyProperties` give them back. The DLL writes them to the saved file
  with the property store of the item.
- **The controls of the app** (`IFileDialogCustomize`): combo boxes, radio button lists, check buttons, edit
  boxes, push buttons, text, separators, menus and visual groups, with their labels, states and the
  `ProminentControl`. They are shown in the order that the app added them.
- **The other options:** each `FOS_*` flag has the Windows behaviour. The note for step 1 lists each flag and
  its test.
- **Memory per app:** the last folder, the window size and the view, by `SetClientGuid`, or else by the program
  path. `SetFolder` and `SetDefaultFolder` have the Windows priority over this memory.

### 6.2 Keyboard

Enter takes the result, Esc cancels, Alt+N goes to the file name box, Alt+D or Ctrl+L to the address bar,
Alt+Up to the parent folder, F5 refreshes, Ctrl+Shift+N makes a new folder, F2 renames. The keys of the main
window that do not conflict with these work also.

## 7. The protocol (`docs/notes/dialog-protocol.md`)

- A named pipe per dialog, `\\.\pipe\ConquerorDialog-<session id>-<random>`. Only the current user has access.
  The picker checks that the client is a process of the same user and session.
- Messages are UTF-8 JSON with a 4-byte length in front, as the other pipes of Conqueror. A version number is in
  the first message. A version that the picker does not know makes the DLL use the Windows dialog.
- From the DLL: `open` (the full state of section 5.1, the owner window, the program path and name, the client
  GUID), `state` (a change that the app made during an event), `answer` (the answer to an event), `close` (the
  app called `Close`).
- From the picker: `ready`, `event` (section 5.4), `result` (paths, type index, properties, control states),
  `cancel`, `error`.
- The DLL never parses paths from the picker as anything other than paths. It makes the shell items itself.

## 8. Setting, registration and safety on the machine

### 8.1 The setting

- Settings, the "Default file manager" group: "Use Conqueror for Open and Save dialogs in other apps". Setup turns it
  on by default (decision of the owner, 2026-12-24). It is not offered in portable mode, because the
  registration must not point to a removable drive.
- The setting writes `HKCU\Software\Classes\CLSID\{FileOpenDialog}` and `{FileSaveDialog}` with `InprocServer32`
  = the full path of the DLL and the `ThreadingModel` of the real class. It writes the same keys in the 32-bit
  view (`HKCU\Software\Classes\WOW6432Node\CLSID`) for the x86 DLL. Before it writes, it saves the earlier values,
  as the default file manager does (`HKCU\Software\Conqueror\Dialogs\Saved`), and the undo puts them back.
- `ConquerorOpen.exe --set-dialogs` and `--undo-dialogs` do the work. `src/plat/win/fm.c` has the code.

### 8.2 Updates and repair

- The DLL files have the version in the name (`ConquerorDialog-<version>.dll`), because a loaded DLL cannot be
  replaced. An update copies the new files, changes the registration, and deletes old files that no process uses.
  It never deletes the file that the registration names. A second install of the same version has the same file name, so setup
  gives a loaded DLL the name `ConquerorDialog-<version>.old1.dll` first (`FREE_DLL` in `cmake/NSIS.template.in`). All registration changes run under one named mutex.
- At each start, Conqueror and the helper check the registration. If the DLL is missing, they point it to the DLL
  of this version, or remove the registration when there is none.
- The uninstaller runs `--undo-dialogs` before it removes files, also when Conqueror is not running. If the DLL
  files are in use, they get the same new name. An uninstall with administrator rights removes them at the next restart.

### 8.3 Apps that fail

- The picker records each dialog that ended without a result or a cancel (the pipe broke). After two such ends for
  one program, Conqueror adds the program to the exclusion list and tells the user once, with an action that
  removes it from the list.
- Settings shows the exclusion list. The user can add and remove programs.

## 9. macOS

macOS gives no supported way to replace the Open or Save panel of another app. Sandboxed apps show the panel from
a separate system process, and the system blocks code in other apps. So the macOS part is approach B:

- A Conqueror panel attaches to the side of the system panel when it opens: pins, Recent, the folders open in
  Conqueror and the last folder of each app. A click moves the system panel to that folder.
- It uses the Accessibility API, so the user must allow Conqueror in Privacy & Security. Without that permission,
  the panel does not show, and Settings tells the user why.
- To confirm in the macOS port: how to move the system panel reliably (Accessibility actions or the Go to Folder
  sheet), the panel of sandboxed apps, and the position on more than one display.

## 10. Order of work

1. **Research and spike.** A pass-through DLL (it only logs and calls the real dialog). Fill the table of
   section 3.2 with a real test of each app kind. Record each `FOS_*` flag and the IIDs that apps ask for. Output:
   `docs/notes/file-dialogs.md`. Stop and tell the owner if the matrix is much smaller than section 3.2 expects.
2. **The DLL in pass-through form** with all interfaces, the trace and the safety of section 5.5. No behaviour
   change. Test with `tests/test_dialog_shim.c`.
3. **The protocol and the picker model** (`picker.c`), with tests: filters, default extension, name checks,
   results.
4. **The picker UI** for Open, Open several files, Select folder and Save, without app controls.
5. **Events, app controls, item filters and Save properties.**
6. **Setting, registration, updates, repair, exclusion list and uninstaller.**
7. **macOS panel** (after the port).

## 11. Exit criteria

- Each app of the caught kinds in the matrix shows the picker for Open, Open several files, Select folder and
  Save, and gets the same result as from the Windows dialog. Check WinForms, WPF, Chromium (with a web upload),
  Electron, Qt and a 32-bit app.
- A test app that uses each `FOS_*` flag, each event and each control type gets the Windows behaviour.
- A picker that is killed during a dialog gives the app the Windows dialog. A missing DLL file is repaired at the
  next start. Off or uninstall puts back the earlier registry values exactly.
- The picker shows within 300 ms with a warm picker ready, as the startup target of the spec.
- Keyboard-only use, Narrator, high contrast and reduced motion work in the picker.
- On macOS, the panel moves the system panel of a sandboxed app and of an app that is not sandboxed.

## 12. Decisions after the builder check (claude, 2026-12-19)

These are claude's decisions. The owner can change them.

1. **Event order.** The spike records the events of the real dialog for each test app (with the trace of the
   pass-through DLL). These traces are the reference. The picker gives the same events in the same order for the
   same user actions. This is an exit criterion for the recorded apps.
2. **Prompts.** The picker asks and the DLL decides. On Save with a file that exists, the DLL first calls
   `OnOverwrite` of the app. When the answer is `FDEOR_DEFAULT`, the picker shows its overwrite prompt. `OnFileOk`
   comes last, after all prompts, unless the reference traces show a different order. The name checks without an
   app sink ("must exist", "path must exist", invalid names) stay in `picker.c`.
3. **Items over the pipe.** Items go as parsing names (`SIGDN_DESKTOPABSOLUTEPARSING`) with a mark "file system or
   not". The picker shows the items that are not in the file system but that Conqueror can show (Home, This PC,
   Network). Before the picker opens, the DLL sends the dialog to Windows when an item that the app gave
   cannot be shown. After the picker opens, the only fallback is a broken pipe (section 5.2, step 6). The DLL makes
   result items with `SHCreateItemFromParsingName`.
4. **Build of the DLL.** C with the static CRT (`/MT`), so that it shares no CRT with the app. The x64 DLL is part
   of the normal build. The x86 DLL builds in a separate build folder (`-A Win32`, target `ConquerorDialog`). The
   DLLs are signed as the other programs of Conqueror are signed. The spike records what Microsoft Defender and
   SmartScreen do with an unsigned DLL.
5. **Owner and focus.** The owner is the root owner of the window that the app gave. With no window, the DLL uses
   the active window of the calling thread. With no window at all, the picker has no owner and opens on the
   monitor of the pointer. Before the request, the DLL calls `AllowSetForegroundWindow` for the picker process.
   The picker is per-monitor DPI aware and follows the monitor of its owner.
6. **The warm picker.** The warm picker is the pipe server on the fixed name
   `\\.\pipe\ConquerorDialog-<session id>-ready`, with one instance. After the first client connects, it closes that
   name, and the helper starts the next warm picker. Without a warm picker, the DLL starts
   `Conqueror.exe --picker --pipe <random name>` and waits on that name. The DLL does not start the helper. The
   warm picker draws nothing while hidden. The spike measures its memory. The 300 ms target is for a warm picker.
   A cold picker must show within 1.5 s, or the DLL uses the Windows dialog.
7. **Threads and objects.** One proxy has one pipe for each `Show`. Two dialogs at the same time are two
   independent pipes and pickers. The proxy keeps a reference to itself during `Show`, so a `Release` of the app
   during `Show` is safe. The registration uses the `ThreadingModel` of the real class, so `Show` runs on a
   single-threaded apartment.
8. **New interfaces.** When the spike or the trace finds an IID that apps ask for, the builder adds it to the proxy
   and to `docs/notes/file-dialogs.md`.
9. **Saved state of the picker.** The picker reads the state of Conqueror (pins, history, views, tags). At the end of
   a dialog it writes, in one transaction with a busy timeout: the memory per app (a new table) and the Recent
   history (not with `FOS_DONTADDTORECENT`). It writes nothing else. Read the rules in `src/db.h` before the change.
10. **Setting changes and running apps.** Apps that are open keep the earlier choice until they close. Settings
    says this under the setting.

## 13. Left to the builder

- The timeouts, the batch sizes and the details of the JSON fields.
- How the picker reuses `ui_files.c`, `ui_side.c` and `ui_chrome.c` (a mode of `App`, or a small window of its own).
- The exact layout of the app controls in the bottom area, in the limits of section 6.

## 13. What is different from this design (2026-12-22)

- `GetOpenFileName` and `GetSaveFileName` do not go through the registered classes. Since 2026-12-24, the background helper catches these dialogs,
  and each other Windows dialog that the DLL does not get (decision of the owner: the setting is for all dialogs). It does not put code into the
  app, as the non-goals say. See "Two ways, one setting" in `docs/notes/file-dialogs.md`.
- A cold picker is ready in 0.4 to 1.3 seconds. The 300 ms of section 11 needs a warm picker, which is not made.
- Office, packaged apps, Chrome, Electron and Qt are not tested. Narrator with the picker is not tested.
- The macOS panel is not made. It needs a Mac for the tests.
- `docs/notes/file-dialogs.md` has the full table of what works.
