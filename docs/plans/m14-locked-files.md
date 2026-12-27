# Milestone 14: locked files, Previous Versions, the Recycle Bin view, elevation, cloud states

This plan is for the task list item "Locked-file processes through the Restart Manager, Previous Versions, the
Recycle Bin view, per-operation elevation, cloud file states." The product rule is in PRODUCT_SPEC.md, "Safety and
recovery".

## 1. Decisions

- One platform header, `src/plat/plat_safety.h`, with its Windows code in `src/plat/win/safety.c`: the Restart
  Manager, the Recycle Bin folders, the shadow copies, the start of the elevated helper and the cloud pin state.
  The Recycle Bin purge goes in `src/plat/win/fileop.c`, next to `plat_recycle_restore`, because it uses the same
  path check.
- Two core modules, with no window: `src/recover.c` (the `$I` records of the Recycle Bin, the list of the
  Recycle Bin, the previous versions of a file, the File History names, the cloud state of an item) and
  `src/elevate.c` (the command line of the elevated helper, which builds it and reads it). `tests/test_recover.c`
  tests them.
- One UI module, `src/ui_safety.c` (header `src/ui_safety.h`): the "In use" sheet, the Recycle Bin view, the
  Previous Versions view, the "Try as administrator" step and the cloud commands. The two views show in place of
  the folder view of a tab, as the tools of `src/ui_tools.c` do. `ui_tools.c` passes its frame, view, keys and
  sheet calls to `ui_safety.c`, so `main.c` and `ui_panels.c` do not change.
- Each action is a command row in `src/ui_commands.c`.

## 2. Locked files

1. `plat_lockers(paths, n, out, cap)`: `RmStartSession`, `RmRegisterResources` (files), `RmGetList`,
   `RmEndSession`. Each program gives its process id, its start time, its name and its kind (window program,
   service, Explorer, console, critical).
2. The transfer report (`ui_transfer.c`) and the delete report (`ui_ops.c`) show "Show what uses it" when an item
   failed with a sharing or lock violation. The button opens the "In use" sheet with the failed items.
3. The sheet lists the programs. Each program has "Switch to" (its main window comes to the front) and "Close"
   (it asks first). Close uses `RmShutdown` without `RmForceShutdown` for that one process (`RM_UNIQUE_PROCESS`),
   so the program can ask to save its work. Conqueror never ends a program by force.
4. Retry runs the same operation again for the failed items only. Skip closes the sheet and leaves them.
5. The command `:inuse [file]` opens the sheet for a file with no operation (no Retry).
6. Found in the live check: the shell's copy engine reports a file in use as `COPYENGINE_E_SHARING_VIOLATION_SRC`
   (0x80270027) and access denied as `COPYENGINE_E_ACCESS_DENIED_SRC`, and it marks the operation as aborted.
   `plat_fileop_err_of` changes these codes to their Win32 codes, so that the sheet opens.
7. `RmShutdown` waits up to 30 seconds for a console program (for example a script) and then returns
   `ERROR_FAIL_SHUTDOWN`. The sheet shows a line while it waits, and a toast tells the result.
8. Retry of a delete does not ask again: the user confirmed the delete before it failed
   (`ui_ops_delete_confirmed`).

## 3. The Recycle Bin view

1. `plat_recycle_bins` gives the folder `<drive>\$Recycle.Bin\<SID of the user>` of each local drive that has one.
2. `recover.c` lists the `$I*` files of each folder and reads them. Version 1 (Windows Vista to 8.1) has a path
   of 260 characters. Version 2 (Windows 10 and later) has the length of the path. Each item gives its path in the
   Recycle Bin (`$R...`), its original path, its size and its delete time.
3. `:recycle [folder]` shows the view. With a folder, the view shows only the items that came from that folder or
   from a folder in it. The sidebar has a "Recycle Bin" row below Network.
4. Restore: `plat_recycle_restore` puts each item back in its original folder (Undo deletes it again to the
   Recycle Bin). A taken name or a missing folder is reported, and the item stays in the Recycle Bin.
5. Delete for good and Empty ask first. Empty deletes the items that the view shows (all items, or the items of
   the folder). `plat_recycle_purge` deletes the `$R` item and its `$I` record.

## 4. Previous Versions

1. Shadow copies: `plat_shadow_roots(volume)` lists the objects `\Device\HarddiskVolumeShadowCopyN`
   (`NtQueryDirectoryObject`) and keeps those with the volume serial number of the volume of the file. A normal
   user can list and read them when the file system permits it. The path of a version is
   `\\?\GLOBALROOT\Device\HarddiskVolumeShadowCopyN\<path below the volume root>`.
2. File History: `%LOCALAPPDATA%\Microsoft\Windows\FileHistory\Configuration\Config1.xml` names the target
   (`<TargetUrl>`, unconfirmed: only documented by examples). The copies are in `<target>\Data\<drive letter>\...`
   with the time in the name: `name (2026_12_18 10_00_00 UTC).ext`.
3. The view lists the versions of the file or folder: the time of the change, the size and the source. Two
   versions of a file with the same time and size are one row (Explorer does the same). A folder has one row for
   each restore point, because the time of a folder does not change when a file in it changes.
4. Open opens the version (a read-only copy). Copy to asks for a folder and copies the version there through the
   transfer engine. Restore moves the current item to the Recycle Bin, then copies the version into its place
   through the transfer engine. Ctrl+Z undoes it (`ui_undo_replace`, as for the Replace of the video editor).
5. For tests and recordings, `CONQUEROR_TEST_SNAPSHOTS=<folder>` (only in a build with `CONQUEROR_DEV_TOOLS`) adds each subfolder of that folder as one more
   snapshot of every volume. This computer has no shadow copies and no File History.

## 5. Per-operation elevation

1. A small program, `ConquerorAdmin.exe` (`src/plat/win/apps/admin_helper.c`), does one operation and exits:
   copy, move, delete to the Recycle Bin, delete for good, or rename. It uses the same engine
   (`plat_fileop_run`). Its exit code is 0 or the first error.
2. Conqueror starts it with `ShellExecuteExW` and the verb `runas` (the UAC prompt), on a worker thread, and waits
   for it. Conqueror itself stays a normal process.
3. When a copy, move, delete or rename fails with "access denied", the report shows "Try as administrator". The
   button runs only the items that failed.
4. `elevate.c` builds the command line from the operation and reads it in the helper. The test runs the helper
   without elevation on a disposable folder, so the operation part is tested. The UAC part needs the owner.

## 6. Cloud file states

1. The state comes from the attributes that the folder listing already has:
   - Online only: `RECALL_ON_DATA_ACCESS`, `RECALL_ON_OPEN` or `OFFLINE`, and not pinned.
   - Always keep: `PINNED`.
   - On this PC: a cloud placeholder (a reparse point in a sync root) with none of the above.
   - Waiting to sync: a file in a sync root that is not a placeholder yet (the provider did not take it).
2. `plat_cloud_root(path)` (`CfGetSyncRootInfoByPath`) tells if the folder of the tab is in a sync root. The
   result is kept for each folder.
3. The Name column shows a small glyph after the name for each state, with the state as the screen-reader text.
4. "Always keep on this device" (`:keep`) sets the pin state `CF_PIN_STATE_PINNED` (`CfSetPinState`), which makes
   the provider download the file. "Free up space" (`:free`) sets `CF_PIN_STATE_UNPINNED`, and the provider then
   removes the local data, as with "Free up space" in File Explorer. Conqueror does not call
   `CfDehydratePlaceholder`, because only the provider can safely remove data that it did not upload yet.
   Outside a sync root the commands show a toast and change nothing (`CfSetPinState` would set the attribute on
   a plain file too).
5. A live check needs a cloud folder: ask the owner first.

## 7. Not in this task

- Restore points of System Restore (they are shadow copies too, and show as such).
- Previous versions on a network share (`FSCTL_SRV_ENUMERATE_SNAPSHOTS`).
- A sync-state check through the placeholder data of each file (`CfGetPlaceholderInfo`).
