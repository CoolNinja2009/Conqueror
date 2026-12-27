# Milestone 14: Conqueror as the default file manager (plan)

Task: "Default file manager" in the task list, milestone 14. The research is in `docs/notes/default-fm.md`.

## 1. Decisions

- 2026-12-18 (owner): setup turns the setting on. The option "Open folders in Conqueror" is chosen on a new
  install. After that, it follows the choice of the user. If the setting is off and the user did not choose,
  Conqueror asks at start, at most two times (section 3).
- A new small Windows program, `ConquerorOpen.exe` (`src/plat/win/apps/fm_helper.c`), does all the work outside
  of Conqueror: the launcher, the registry changes and their undo, the watch of Explorer windows, the tray icon
  and the dialog jump hotkey. It has no Bare window, so it starts fast.
- The registry code is in `src/plat/win/fm.c` (interface `src/plat/plat_fm.h`). Conqueror and the helper use it.
  Conqueror calls it only to read the state and to start the helper. No code outside `src/plat/` touches the
  registry.
- The helper writes the same keys as Files (section 2.1 of the note): `Folder\shell\open` and
  `Folder\shell\explore` with an empty `DelegateExecute`, and the Win+E key
  `CLSID\{52205fd8-5dfb-447d-801a-d0b52f2e83e1}\shell\opennewwindow`.
- Before it writes a value, the helper saves the earlier value (or "none") under
  `HKCU\Software\Conqueror\DefaultFM\Saved` (all users: `HKLM\Software\Conqueror\DefaultFM\Saved`). The undo puts
  the saved values back exactly, and then deletes the keys that it made and that are empty.
- The helper opens Explorer with `ShellExecuteEx` (`SEE_MASK_IDLIST | SEE_MASK_CLASSKEY`) and a class key of its
  own, `HKCU\Software\Conqueror\ExplorerFolder`. That key holds the Windows values of the open verb
  (`%SystemRoot%\Explorer.exe`, `DelegateExecute` = `{11dbb47c-a525-400b-9e80-a54615a090c0}`). Thus a fallback
  does not come back to the helper. If this fails, the helper runs `explorer.exe <path>`. (A direct call of the
  verb handler through `IExecuteCommand::Execute` crashed in a test, also with a site and `IInitializeCommand`.)

## 2. The launcher (`ConquerorOpen.exe [path]`)

1. If `Conqueror.exe` is not next to the helper, undo the setting (user and, when it can, all users), then open
   the path in Explorer.
2. No path (Win+E on older builds): start Conqueror with Home.
3. A file-system folder, a drive, a UNC share, This PC (`::{20D04FE0-...}`, `shell:MyComputerFolder`) or Home
   (`::{f874310e-...}`, `::{679f85cb-...}`): start Conqueror with the path. This PC and Home become `:pc` and
   `:home` arguments.
4. All other paths (Control Panel, Recycle Bin, libraries, other `shell:` paths): open them in Explorer. If
   explorer.exe started the helper and an Explorer window shows the Control Panel or a parent of the folder,
   navigate that window (as Files does).
5. `SHOpenFolderAndSelectItems`: done on 2026-12-19 (owner request, section 7).

## 3. The setting

- Settings, Startup: "Open folders in Conqueror" (this user), "For every user of this PC" (asks for an
  administrator through UAC, the helper runs with `runas`), "Catch File Explorer windows (Win+E)", "Show in the
  notification area" and "Folder jump in Open and Save dialogs (Ctrl+G)".
- Commands: `:fm on`, `:fm off`, `:fm all`, `:fm all off`, `:explorer [folder]` (opens a folder in File Explorer).
- One-click undo: "Open folders in Conqueror" off runs the undo. The toast has Undo, which sets it again.
- At start, when the setting is off and the user did not choose ("Decided" is 0), Conqueror shows a toast:
  "Open folders from the desktop and other apps in Conqueror?" with "Make default" (`:fm on`). It asks at most two
  times ("Asked" counts them), once in a start. A capture or a recording does not ask (`CONQUEROR_FM_ASK=1` makes it
  ask, for a test). A choice in Settings, with `:fm` or in setup sets "Decided" to 1.
- At start, Conqueror reads the keys. If the setting is on and a key is gone or changed, it shows a toast: "Windows
  reset the folder association" with "Set again". It never sets the keys again with no question.

## 4. The background helper (`ConquerorOpen.exe --background`)

- One instance for each user session (a named mutex). It starts at sign-in (an `HKCU\...\Run` value that the
  setting writes) and when Conqueror starts, while the default file manager, the tray icon or the dialog jump is
  on.
- The Explorer watch: `IShellWindows` with `DShellWindowsEvents::WindowRegistered`. For a new Explorer window, it
  reads the folder. If Conqueror can show the folder, it closes the window (`IWebBrowser2::Quit`) and starts
  Conqueror with the folder. A window that `:explorer` opened is not caught (a marker with the path and the time).
  With `CONQUEROR_FM_LOG=<file>` it logs the time from the registration to the close. This is the measure that the
  task asks for.
- The tray icon (option): a menu with "New window" and "Exit". "Exit" stops the helper.
- The dialog jump (option): Ctrl+G. A low-level keyboard hook takes Ctrl+G only while an Open or Save dialog has
  the focus, and lets the key go on in all other windows. (A global hotkey takes the key from all apps, and
  Ctrl+Alt+G was already in use on the test PC.) The dialog goes to the folder of the Conqueror window that was
  active last. Each Conqueror window writes its folder to shared memory (`Local\ConquerorFm`) when the folder
  changes.

## 5. The installer

- The option "Open folders in Conqueror" (`SecFolders`) runs `ConquerorOpen.exe --set user`. For this user, the
  helper then also turns on the Explorer watch and the `Run` value, as Settings does. Setup writes "Decided" = 1.
- `PreselectFolders` (in `.onInit`) unchecks the option when "Decided" is 1 and the setting is off. If the user
  unchecks the option while the setting is on, setup runs `--undo user`. A new install has no "Decided", so the
  option is chosen.
- A last hidden section starts the helper (`--background`). It stops at once when no option is on.
- An update runs the old uninstaller with `/UPDATE`. That uninstaller keeps `HKCU\Software\Conqueror` (the saved
  values for the undo, and the options). The uninstaller of 19b26c8 deleted it. For that case, `plat_fm_set` does
  not save a command of a `ConquerorOpen.exe` as the earlier value: the undo removes it.
- The uninstaller runs `ConquerorOpen.exe --undo` (user) before it deletes the files, stops the helper and removes
  the `Run` value. It cannot undo the all-users keys without an administrator. The launcher of step 2.1 covers that
  case: the first folder open after the uninstall goes to Explorer and removes the keys.

## 6. Checks

- `tests/test_fm.c`: the path classification, and the set, check and undo against a test key
  (`HKCU\Software\Conqueror\Test\Classes` in place of `HKCU\Software\Classes`), with an earlier value that must come
  back.
- Live, in the owner's session (the Terminal panel, because this session has a private copy of HKCU): set, a
  double-click on a desktop folder, Win+E, a Control Panel open, the undo, and the uninstall.

## 7. Open after this task

- `SHOpenFolderAndSelectItems` ("Show in folder", "Open file location"): done on 2026-12-19 (owner request).
  Before, the caller waited 20 s for a shell window of the folder and then gave up with no selection. Now the
  launcher starts Conqueror at once, then registers a hidden shell window of the folder in `IShellWindows`
  (`RegisterPending`, `Register`, `OnNavigate`, as the Files launcher does). The window is an `IWebBrowserApp`, an
  `IServiceProvider` and an `IShellView`; `SelectItem` gives the item. The launcher posts the name in the shared
  memory `Local\ConquerorFmSelect` (`plat_fm_post_select`). The Conqueror window of that folder looks for it for
  12 s (each 30 ms for the first 2 s), and selects it when its active tab shows the folder. The shell window stays
  registered for 10 s, so a later "Show in folder" of the same folder also gets a fast answer. When no window
  takes an item in 700 ms (counted from when the started window shows), the launcher starts a new window with
  `--select`. A plain folder open waits for nothing. Measured: the call returns in 280 to 410 ms, and the item
  shows selected.
- `explorer.exe /select,`: done on 2026-12-18 (owner request). The watch reads the selected item of the caught
  window. A window of a file-system folder gets 300 ms to show its selection. Conqueror then starts with
  `--fm <folder> --select <name>`, and the list selects and shows that item.
- The watch hides a new File Explorer window when Windows shows it (a `SetWinEventHook` on `EVENT_OBJECT_SHOW`
  for the class `CabinetWClass`). Explorer registers a new window about 15 ms before it shows it, so before this
  change the watch found the window while it was not visible yet, did not hide it, and the window showed until the
  close (0.2 s to 3 s). Measured live on build 26300 after the change: the window is hidden 15 to 80 ms after it
  shows, and it closes 265 to 565 ms after its registration (the 300 ms wait for a selection is in that time). A
  window that Conqueror opened on purpose (the marker of `plat_fm_open_in_explorer`) stays visible. A hidden window
  that does not register in 3 s comes back. A window that goes back to Explorer (Control Panel) comes to the front.
- The `--fm` window comes to the front (`plat_window_front`): an empty mouse input, then the Alt key if Windows
  still refuses. It tries for 2 s, until the window stays in front for 0.4 s. Do not use `AttachThreadInput`:
  when the thread detached, Windows gave the front back to the other window after 60 ms (measured).
