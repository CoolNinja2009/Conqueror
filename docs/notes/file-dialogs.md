# The Open and Save dialogs of other apps on Windows: what works

Design: `docs/plans/m18-file-dialogs.md`. Protocol: `docs/notes/dialog-protocol.md`. Test: `tools/test_dialogs.ps1`
(real apps, the real registration, the real picker), `tools/test_dialogs_browser.py` (the same with a browser) and
`tests/test_dialogs.c` (the DLL with a test picker).

## Which apps get the picker

| App kind | Result | How it was checked |
|---|---|---|
| WinForms, WPF, 64-bit | Picker | `tools/test_dialogs.ps1`, 2026-12-22 |
| WinForms, WPF, 32-bit | Picker, through `ConquerorDialog32` | The same with `-X86` |
| Native C with `CoCreateInstance` | Picker | The same, `tests/dialog_host.c` |
| `GetOpenFileName`, `GetSaveFileName` | Windows dialog | The same, the cases `legacy` (they fail on purpose, use `-Only legacy`) |
| Apps that run as administrator | Windows dialog | Not tested. Windows documents that COM does not read `HKCU` classes there |
| Brave, Edge (Chromium) | Picker, for the upload of a page and for Save | `tools/test_dialogs_browser.py`, 2026-12-24 |
| Packaged apps, Office, Chrome, Electron, Qt | Not tested here | Another project reports that Chrome works and that the packaged Notepad does not |

Ctrl+G (the folder jump of milestone 14) stays for the apps that keep the Windows dialog.

## When each app gets the Windows dialog

The setting for other apps is off. Look for the key `HKCU\Software\Conqueror\Dialogs\Saved`, which is there only while the
setting is on. The switch "Use the Conqueror picker inside Conqueror" and the file `picker.enabled` of setup do not change
other apps.

## When a caught app still gets the Windows dialog

- The app asks for an interface that the DLL does not know. The trace gives its IID.
- The app uses `SetFilter`, `SetProperties`, `SetCollectedProperties` or `SetNavigationRoot`, or the option
  `FOS_ALLNONSTORAGEITEMS`. The picker does not have these parts.
- `CONQUEROR_NO_DIALOG=1` is set, the app is on the list in Settings, or the picker failed in it two times.
- The picker does not start, does not get ready in 12 s, or ends before a result.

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
reason for a fallback.
