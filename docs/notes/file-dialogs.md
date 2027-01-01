# The Open and Save dialogs of other apps on Windows: what works

Design: `docs/plans/m18-file-dialogs.md`. Protocol: `docs/notes/dialog-protocol.md`. Test: `tools/test_dialogs.ps1`
(real apps, the real registration, the real picker), `tools/test_dialogs_browser.py` (the same with a browser),
`tools/test_dialog_catch.py` (the dialogs that the helper catches) and `tests/test_dialogs.c` (the DLL with a test picker).
`tools/test_dialog_owned.py <Conqueror.exe>` is the app that asks, with its own window, on a hidden desktop. Use it after a change of
the window or of drag and drop: `--picker` without a pipe has no owner window, and did not show the faults of a real dialog.

## Two ways, one setting

1. **The DLL** (`apps/dialog_shim.c`). COM loads `ConquerorDialog.dll` into the app in the place of the dialog. The picker gets all
   that the app asked for. This is the better way, so it comes first.
2. **The catch** (`apps/dialog_catch.c`), for each Windows dialog that still opens. It is a part of the background helper
   (`ConquerorOpen.exe --background`), which starts at sign-in while the setting is on. No code goes into the app.
   - The helper gets an event for each new window of the class `#32770`. A thread for that window finds out if it is an Open, Save
     or Select folder dialog, from the fixed numbers of its controls. So the language of Windows is not important.
   - It makes the dialog transparent, usually before Windows shows it, and starts the picker.
   - For the answer, it writes the path into the name box of the hidden dialog and presses OK. The app gets the result from its own
     dialog. The question to replace a file gets Yes only when the user agreed in the picker. Each other message of the app
     comes to the front, and after it the picker is still there.
   - When something fails, the Windows dialog is visible again. When the helper ends, the picker gives the dialog back.
     When the picker ends, the helper does it.
   - The DLL holds the event `Local\ConquerorDialogWindows-<thread>` while it shows the Windows dialog on purpose (an app on the
     list, a failure). The helper then leaves that dialog alone.

## Which apps get the picker

| App kind | Result | How it was checked |
|---|---|---|
| WinForms, WPF, 64-bit | Picker | `tools/test_dialogs.ps1`, 2026-12-22 |
| WinForms, WPF, 32-bit | Picker, through `ConquerorDialog32` | The same with `-X86` |
| Native C with `CoCreateInstance` | Picker | The same, `tests/dialog_host.c` |
| `GetOpenFileName`, `GetSaveFileName`, also the old layout ("Look in") | Picker, through the catch | `tools/test_dialog_catch.py`, 2026-12-24 |
| Apps that use a part that the DLL does not have (`SetNavigationRoot` and others) | Picker, through the catch | The same, `dll-foreign` |
| Apps that run as administrator | Windows dialog | Not tested. COM does not read `HKCU` classes there, and Windows refuses messages of a normal program |
| "Browse for folder" with only a tree (`SHBrowseForFolder`), and dialogs in the style of Windows 3.1 | Windows dialog | Not made |
| Apps that draw their own file window | Their own window | It is not a dialog of Windows |
| Brave, Edge (Chromium) | Picker, for the upload of a page and for Save | `tools/test_dialogs_browser.py`, 2026-12-24 |
| Packaged apps (Notepad), Office, Chrome, Electron, Qt | Not tested here | They use the same dialogs, so one of the two ways must get them |

Ctrl+G (the folder jump of milestone 14) stays for the apps that keep the Windows dialog.

## When each app gets the Windows dialog

The setting for other apps is off. Look for the key `HKCU\Software\Conqueror\Dialogs\Saved`, which is there only while the
setting is on. The switch "Use the Conqueror picker inside Conqueror" and the file `picker.enabled` of setup do not change
other apps.

An update can also turn it off (up to 1.0.3). Setup could not replace a `ConquerorOpen.exe` that still ran, and told nothing. The old helper
then looked for the DLL of its own version, and `--set-dialogs` failed. To see this, compare the version of `ConquerorOpen.exe` with
`Conqueror.exe`. Since 1.0.4, setup gives the old helper a different name first (`FREE_OPEN`, `tools/test_setup_locked.py`).

## When a caught app still gets the Windows dialog

- The app uses the option `FOS_ALLNONSTORAGEITEMS` (items that are not files).
- `CONQUEROR_NO_DIALOG=1` is set, the app is on the list in Settings, or the picker failed in it two times.
- The picker does not start, does not get ready in 12 s, or ends before a result.

## What the catch does not know

The helper sees only the window. So these parts are different from the DLL:

- The pattern of a file type comes from its label, for example "Text (\*.txt)". A label without a pattern shows all files.
- The picker does not know if the file must exist. When Windows or the app refuses a name, its message shows.
- Lists, check boxes, radio buttons, text boxes and buttons of the app are in the picker. Other controls and previews of the app are not.
- In the old layout, the first folder is the folder that the app used last in Conqueror, because that dialog shows only a name.
- "Several files" comes from UI Automation, which can take seconds in a busy app. The picker does not wait for it.

## Options (`FOS_`)

| Option | In the picker |
|---|---|
| `OVERWRITEPROMPT`, `CREATEPROMPT` | The question in the footer. A second Enter says yes |
| `PICKFOLDERS`, `ALLOWMULTISELECT` | Yes. Several names with quotes also work |
| `PATHMUSTEXIST`, `FILEMUSTEXIST`, `NOVALIDATE`, `NOREADONLYRETURN`, `STRICTFILETYPES` | Yes |
| `SHAREAWARE` | The app decides first. Then the picker tells that another program uses the file |
| `NODEREFERENCELINKS` | Without it, a shortcut gives its target |
| `DONTADDTORECENT`, `FORCESHOWHIDDEN`, `FORCEPREVIEWPANEON`, `OKBUTTONNEEDSINTERACTION` | Yes |
| `HIDEMRUPLACES`, `HIDEPINNEDPLACES`, `DEFAULTNOMINIMODE`, `NOTESTFILECREATE`, `SUPPORTSTREAMABLEITEMS` | No effect |
| `NOCHANGEDIR` | The picker never changes the current folder of the app |

## What the dialog does, and what it leaves to the main window

- The window of the dialog belongs to the window of the app. Find it with `win_main_window()` (`src/plat/win/win.h`), never with a
  check for a window without an owner. `tests/test_main_window.c` tests it.
- New folder, rename, delete, copy, paste, Quick ZIP, undo and drag work in the list. The name field follows a rename.
- A copy, a delete or an archive job goes on after the dialog closes. The process ends after the job. A job that needs an answer stops.
- There is one folder and no tab strip. "Open in new tab" and the tools of the main window are not in the menus, and their commands
  give a message (`not_in_dialog` in `ui_commands.c`, `dialog_row` in `ui_context.c`).
- Tree view, the Recycle Bin and the Network group are not there. A folder with a saved Tree view shows Details, and keeps its saved view.

## Decisions (2026-12-22)

1. **No warm picker.** A cold picker was ready in 0.4 to 1.3 s in the tests, with up to four starts at the same time. A
   warm picker would keep a hidden process with a GPU device for all the time. Look at this again if the start feels slow.
2. **12 s, not 1.5 s, before the fallback.** A slow disk must not show two dialogs. A picker that ends early gives the
   Windows dialog at once.
3. **The memory for each app is in the settings table** (`dialog.dir|<app>`), not in a new table. "Clear recent
   locations" removes it.
4. **The small form of Save ("Hide folders") is not there.**

## A manual test

Set `CONQUEROR_DIALOG_TRACE=<file>` for the app. The file gets one line for each step, each unknown interface and each
reason for a fallback. For the catch, set `CONQUEROR_FM_LOG=<file>` for `ConquerorOpen.exe`.
