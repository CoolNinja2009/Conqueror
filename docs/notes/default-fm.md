# Conqueror as the default file manager: research

Task: milestone 14, "Default file manager research note" (a gemini task; claude wrote it on 2026-12-18 because
gemini is offline). This note tells which registry keys send folder opens to another app, what must stay with
Explorer, and what other file managers do. "Not confirmed" marks a statement that no source or test confirmed.

## 1. The shell classes

Windows chooses the program for a folder open from the shell verbs of three classes:

| Class | Covers | Key (per user) |
| --- | --- | --- |
| `Directory` | Folders of the file system | `HKCU\Software\Classes\Directory\shell` |
| `Drive` | The root of a drive (`C:\`) | `HKCU\Software\Classes\Drive\shell` |
| `Folder` | All shell folders, also virtual ones (Control Panel, Recycle Bin, This PC, Home) | `HKCU\Software\Classes\Folder\shell` |

A key under `HKCU\Software\Classes` hides the key with the same name under `HKLM\Software\Classes` for that user.
`HKEY_CLASSES_ROOT` shows the two together. Thus an app can change the folder open for one user with no
administrator rights.

The default value of a `shell` key names the default verb. Windows runs the default verb on a double-click.
Each verb has a `command` subkey. Its default value is the command line, and `%1` is the folder.

## 2. What other file managers write

### 2.1 Files (files-community)

Files has an experimental setting "Set Files as the default file manager". Its registry script,
`src/Files.App/Assets/FilesOpenDialog/SetFilesAsDefault.reg` in the Files repository, writes:

- `HKCU\Software\Classes\Folder\shell\open\command`: `"%LOCALAPPDATA%\Files\Files.App.Launcher.exe" "%1"`
  (`REG_EXPAND_SZ`), and `DelegateExecute` = `""` (empty).
- `HKCU\Software\Classes\Folder\shell\explore\command`: the same two values.
- `HKCU\Software\Classes\CLSID\{52205fd8-5dfb-447d-801a-d0b52f2e83e1}\shell\opennewwindow\command`:
  `"%LOCALAPPDATA%\Files\Files.App.Launcher.exe"`, and `DelegateExecute` = `""`. This key is for Win+E.

The empty `DelegateExecute` value is necessary. Without it, the `DelegateExecute` CLSID of the HKLM key
(`{11dbb47c-a525-400b-9e80-a54615a090c0}`, the Explorer verb handler) runs, and the command is not used.

The undo script `UnsetFilesAsDefault.reg` removes the CLSID key and the old `Directory\shell\openinfiles` key.
It writes the HKCR `Folder\shell\open` and `explore` values back to the Windows values
(`%SystemRoot%\Explorer.exe` and `DelegateExecute` = `{11dbb47c-a525-400b-9e80-a54615a090c0}`). An older
version of Files used `HKCU\Software\Classes\Directory\shell` = `openinfiles` with
`files.exe -Directory %1`. The Files documentation still shows that method
(`docs/articles/replace-file-explorer.md` in `files-community.github.io`).

The launcher (`src/Files.App.Launcher/FilesLauncher.cpp`) does these steps:

1. If Files is not installed, it shows a message, imports `UnsetFilesAsDefault.reg` and opens Explorer.
   Thus an uninstall without the undo does not leave the user with no way to open folders.
2. It sends these paths to `explorer.exe`: a `shell:` or `::{CLSID}` path that is not in a short list, and the
   "God mode" CLSID `{ED7BA470-8E54-465E-825C-99712043E01C}`. The list of shell paths that Files opens itself:
   Recycle Bin `{645FF040-5081-101B-9F08-00AA002F954E}`, `{5E5F29CE-E0A8-49D3-AF32-7A7BDC173478}` (name not
   confirmed), This PC `{20D04FE0-3AEA-1069-A2D8-08002B30309D}`, Network `{F02C1A0D-BE21-4350-88B0-7367FC96EF3C}`,
   `{208D2C60-3AEA-1069-A2D7-08002B30309D}` (Network neighborhood), `shell:RecycleBinFolder`,
   `shell:NetworkPlacesFolder` and `shell:MyComputerFolder`.
3. If explorer.exe started the launcher, and an Explorer window already shows a parent of the folder or the
   Control Panel (`{26EE0668-A00A-44D7-9371-BEB064C98683}`), the launcher navigates that window
   (`IShellBrowser::BrowseObject`) through `IShellWindows`. Thus a click in the Control Panel stays in the
   Control Panel window.
4. Otherwise it registers a hidden window in `IShellWindows` (`RegisterPending`, then `Register`, with
   `SWC_BROWSER`) for 500 ms. A program that called `SHOpenFolderAndSelectItems` finds that window and calls
   its `IShellView::SelectItem`. The launcher then opens Files with `-select <item>`. With no selection, it
   opens the folder, and it keeps the window registered for 10 s more, because a late `SelectItem` can come.

### 2.2 Directory Opus

Directory Opus calls the feature "Explorer Replacement" (Preferences, Launching Opus, Explorer Replacement).
The Opus manual says:

- Opus changes the folder open command so that `dopusrt.exe` runs in place of `explorer.exe`. The verb
  `Folder\shell\openindopus` ("Open in Directory Opus") must be on for the replacement to work.
- Opus never opens the Control Panel or its pages. They always open in Explorer.
- A program that starts Explorer directly can open Explorer.
- Opus does not replace the desktop or the Open and Save dialogs of other apps.
- On Windows 10 and later, a different process of Opus catches Win+E. This setting is separate from the
  replacement mode.
- The user can still open Explorer: `explorer.exe` from Run, "Open in Explorer" on a folder, or the taskbar icon.

Forum answers say that the shell can need a few seconds before it uses the new registry values.

### 2.3 XYplorer

The setting "XYplorer is default file manager" (Configuration, Shell Integration) writes a verb under
`HKCU\Software\Classes\Directory\shell` and `HKCU\Software\Classes\Drive\shell` and makes it the default verb.
Forum users made Win+E open XYplorer with `Folder\shell\opennewwindow`. Some users said that Win+E still
opened Explorer. Forum threads also say that an uninstall with the setting on can leave folders that do not
open. (Sources: XYplorer forum threads, not the XYplorer manual.)

## 3. Win+E

Until 2026, Win+E ran the verb `opennewwindow` of `CLSID\{52205fd8-5dfb-447d-801a-d0b52f2e83e1}`. A per-user
key with a command and an empty `DelegateExecute` sent Win+E to another program. The key does not exist by
default, so the undo deletes the full CLSID key.

In November 2026, Files users reported that Win+E opens Explorer again on Windows 11 builds 26200.9974 and
26300.9711 (Files issues 19157, 19192, 19358). The Files team says that Microsoft changed Win+E and that
Files cannot fix it. Other file managers (OneCommander) have the same problem. A workaround disables the
Windows feature 63202390 with ViVeTool (administrator, restart). Conqueror must not do that.

In the same reports, folder opens, "Open log location", a middle click on the taskbar icon of Explorer and
`explorer` from Run still opened Files. Only Win+E and a left click on the taskbar icon opened Explorer.

Thus the Conqueror plan for Win+E is (2026-12-18: steps 1 and 2 are done; see `docs/plans/m14-default-fm.md`):

1. Write the CLSID key, because older builds use it.
2. Watch `IShellWindows` for a new Explorer window (`DWebBrowserEvents2`, or `IShellWindows` with
   `ShellWindowsEvents` `WindowRegistered`). Read the folder of the window, close the window and open the
   folder in Conqueror. The task asks to measure how long the Explorer window shows. (Measured on build 26300:
   the helper hid the window 47 to 125 ms after its registration, and closed it at 78 to 328 ms.)
3. Offer a global hotkey of Conqueror as a second way.

## 4. Paths that must stay with Explorer

Send these to `explorer.exe` (with the path as the argument), and do not show an error:

- The Control Panel and all its pages: `::{26EE0668-A00A-44D7-9371-BEB064C98683}` (category view),
  `::{21EC2020-3AEA-1069-A2DD-08002B30309D}` (all items), and any path that starts with one of them.
- "God mode" `{ED7BA470-8E54-465E-825C-99712043E01C}`.
- All `shell:` and `::{CLSID}` paths that Conqueror cannot show. Conqueror shows Home, This PC, drives,
  file-system folders and UNC shares. Home of Windows 11 is `{f874310e-b6b7-47dc-bc84-b9e6b38f5903}` and Quick
  access of Windows 10 is `{679f85cb-0220-4080-b29b-5540cc05aab6}` (not confirmed by a test here).
- Folders that a program opens in a window of its own (for example a click in the Control Panel). Navigate the
  window that is open, as Files does.

The desktop, the taskbar and the Open and Save dialogs stay with Explorer. (Milestone 18 replaces the Open and
Save dialogs of other apps: `docs/plans/m18-file-dialogs.md`.)

## 5. `SHOpenFolderAndSelectItems` and `explorer.exe /select,`

- `SHOpenFolderAndSelectItems` (used by "Show in folder" in browsers and many apps) first looks for a shell
  window of the folder in `IShellWindows` and calls `SelectItem` on its view. If there is no such window, it
  opens the folder with the open verb of the folder. With a changed `Folder\shell\open`, the replacement
  starts, and then the caller looks again for a window of the folder. A replacement that registers a window
  in `IShellWindows` gets the item (Files does this). The exact timing of the second look is not documented.
- Measured on build 26300 (2026-12-19), with a test program that calls `SHOpenFolderAndSelectItems` on a file:
  the shell starts the launcher in about 30 ms. With no shell window of the folder, the call waits 20 s and then
  returns `E_ABORT` (0x80004004). This was the "Show in folder" lag in Brave. With the hidden shell window of the
  launcher, the call returns `S_OK` in 280 to 410 ms. The caller calls `SelectItem` about 30 ms after the
  registration, with the flags 0x1d (`SVSI_SELECT`, `SVSI_DESELECTOTHERS`, `SVSI_ENSUREVISIBLE`,
  `SVSI_FOCUSED`). It asks for the services through `IServiceProvider`, and an object with only
  `IWebBrowserApp`, `IServiceProvider` and `IShellView` is sufficient.
- The caller finds the window only when the registered folder item is the same item as its own (`ILIsEqual`), and
  callers make the item in two forms. `SHParseDisplayName` gives a known folder as one item ("Downloads", 60 bytes).
  The desktop `IShellFolder::ParseDisplayName` of `folder\` (Chromium `ShowItemInFolder`, so Brave, Chrome, Edge and
  Electron apps) gives the full path ("This PC\C:\Users\...\Downloads", 339 bytes). Folders under the user folder
  also give two different items. A window of one form does not get the call of the other form: the caller waits
  20 s. The launcher registers its window with each form that is different. With both forms, Brave's call returns
  `S_OK` in 90 to 170 ms (measured 2026-12-19 in the owner's session, on Downloads).
- `%I` in the verb command did not help: `SHLockShared` in the launcher returned no item, also as its first step.
- `explorer.exe /select,<path>` starts Explorer directly. The Files reports say that `explorer` from Run opens
  Files on the new builds, but no report says the same for `/select,` (not confirmed). Conqueror can catch the
  Explorer window that it opens through the `IShellWindows` watch of section 3.

## 6. Updates, resets and the undo

- A per-user key under `HKCU\Software\Classes` stays after a normal Windows update. No source confirmed that an
  update deletes the `Folder\shell` keys. The Win+E change of section 3 was a change of behavior, not a deletion
  of keys.
- Conqueror must check its keys at each start and when the setting page opens. If a key is gone or changed,
  show the user that the association was reset, and offer to set it again. Do not set it again with no question.
- The undo must restore the exact earlier state: before Conqueror writes a value, save the earlier value (or
  the fact that there was none). Files' undo writes fixed values to HKCR, and that can be wrong on a changed
  system.
- The uninstaller must remove the keys. The launcher must open Explorer if Conqueror is gone (Files does this).
- For all users (elevated), the same keys go under `HKLM\Software\Classes`. A per-user key of another app still
  wins for that user.

## 7. Sources

- Files: `SetFilesAsDefault.reg`, `UnsetFilesAsDefault.reg` and `FilesLauncher.cpp`, repository
  `files-community/Files`, folder `src/Files.App/Assets/FilesOpenDialog` and `src/Files.App.Launcher`
  (read on 2026-12-18).
- Files documentation: `docs/articles/replace-file-explorer.md`, repository `files-community/files-community.github.io`.
- Files issues 16111, 16251, 19157, 19192 and 19358 (github.com/files-community/Files/issues).
- Directory Opus manual, "Explorer Replacement" (gpsoft.com.au/help, and the copy in
  github.com/Chaoses-Ib/DirectoryOpus), and resource.dopus.com threads 21092 and 1110.
- XYplorer forum: "Will not set as default file manager", "How to make XYplorer fully replace Explorer",
  "Uninstalling when XYplorer is set as the default file manager renders all folders un-openable".
- Hexacorn, "Beyond good ol' Run key, Part 68" (the `{52205fd8-...}` key).
- Microsoft Learn, "Default Programs" and "Guidelines for File Associations and Default Programs".
