# Transfer engine research note (`IFileOperation`, `CopyFile2`, Clipboard & OLE Drag/Drop)

Sources: Microsoft Learn Win32 / Shell API documentation (cited inline and listed in Section 10) and Windows SDK `10.0.26100.0` headers (`ShObjIdl_core.h`, `shellapi.h`, `sherrors.h`, `WinBase.h`, `ShlObj_core.h`, `OleIdl.h`, `ole2.h`) for exact constants and signatures. Documentation-only research; behaviors not explicitly stated by Microsoft's docs are marked **Unconfirmed** and need empirical verification.

---

## 1. `IFileOperation` and `IFileOperationProgressSink`

`IFileOperation` (`shobjidl_core.h`, Windows Vista+) replaces `SHFileOperation` and operates on `IShellItem` / `IShellItemArray` objects in a queued model: configure flags (`SetOperationFlags`), attach a sink (`Advise`), queue one or more operations (`CopyItem`/`CopyItems`, `MoveItem`/`MoveItems`, `DeleteItem`/`DeleteItems`, `RenameItem`/`RenameItems`, `NewItem`), execute them (`PerformOperations`), check `GetAnyOperationsAborted`, and detach (`Unadvise`). COM must be initialized as a **Single-Threaded Apartment (`COINIT_APARTMENTTHREADED`)** on the thread using `IFileOperation` ([IFileOperation](https://learn.microsoft.com/en-us/windows/win32/api/shobjidl_core/nn-shobjidl_core-ifileoperation)).

### 1.1 `IFileOperationProgressSink` callbacks

A sink can be attached globally via `IFileOperation::Advise` (receives events for all queued actions) or per item via the `pfopsItem` parameter on `CopyItem`, `MoveItem`, `DeleteItem`, `RenameItem`, and `NewItem` (`ShObjIdl_core.h:17274-17380`).

| Callback (`IFileOperationProgressSink`) | When it fires | Key parameters |
| --- | --- | --- |
| `StartOperations` | Once, right after `PerformOperations` starts, before any item runs | — |
| `FinishOperations(hrResult)` | Once, after the final operation completes | `hrResult`: overall execution `HRESULT` |
| `UpdateProgress(iWorkTotal, iWorkSoFar)` | Periodically during the batch | Aggregate work units done vs total |
| `ResetTimer`, `PauseTimer`, `ResumeTimer` | **Not supported** by `IFileOperation` | Docs note these timer methods are not supported ([IFileOperationProgressSink](https://learn.microsoft.com/en-us/windows/win32/api/shobjidl_core/nn-shobjidl_core-ifileoperationprogresssink)) |
| `PreCopyItem` / `PostCopyItem` | Before / after each copied file or folder | `dwFlags` (`TRANSFER_SOURCE_FLAGS`), `psiItem`, `psiDestinationFolder`, `pszNewName`, `hrCopy`, `psiNewlyCreated` |
| `PreMoveItem` / `PostMoveItem` | Before / after each moved file or folder | `dwFlags`, `psiItem`, `psiDestinationFolder`, `pszNewName`, `hrMove`, `psiNewlyCreated` |
| `PreDeleteItem` / `PostDeleteItem` | Before / after each deleted file or folder | `dwFlags`, `psiItem`, `hrDelete`, `psiNewlyCreated` |
| `PreRenameItem` / `PostRenameItem` | Before / after each renamed item | `dwFlags`, `psiItem`, `pszNewName`, `hrRename`, `psiNewlyCreated` |
| `PreNewItem` / `PostNewItem` | Before / after each created item | `dwFlags`, `psiDestinationFolder`, `pszNewName`, `pszTemplateName`, `dwFileAttributes`, `hrNew`, `psiNewItem` |

#### Which callbacks fire for Copy, Move, and Delete (including recursion)

- **Copy (`CopyItem` / `CopyItems`)**: Fires `StartOperations` -> `PreCopyItem` / `PostCopyItem` (with `UpdateProgress` interleaved) -> `FinishOperations`. When copying a directory, `IFileOperation` traverses subfolders recursively and fires `PreCopyItem` / `PostCopyItem` for **each traversed child file and subfolder**, not only the top-level queued folder ([PostCopyItem](https://learn.microsoft.com/en-us/windows/win32/api/shobjidl_core/nf-shobjidl_core-ifileoperationprogresssink-postcopyitem)).
- **Move (`MoveItem` / `MoveItems`)**: Fires `PreMoveItem` / `PostMoveItem`.
  - **Same-volume folder move**: Typically executes as a single directory move/rename without copying children (`PreMoveItem` / `PostMoveItem` for the folder).
  - **Cross-volume move or folder merge**: Traverses children and fires `PreMoveItem` / `PostMoveItem` for individual child items too (**Unconfirmed** in Microsoft Learn: exact conditions under which `IFileOperation` suppresses vs fires `PreMoveItem`/`PostMoveItem` for children during same-volume vs cross-volume folder moves and folder merges; code should always match `psiItem` against top-level queued items rather than assuming 1:1 callbacks, as `src/ops.c` already does).
- **Delete (`DeleteItem` / `DeleteItems`)**: Fires `PreDeleteItem` / `PostDeleteItem`. For recursive permanent deletion of a folder, child items can also trigger `PreDeleteItem` / `PostDeleteItem` (**Unconfirmed** in Microsoft Learn: exact child-callback granularity for Recycle Bin vs permanent delete).

### 1.2 Telling per-item success, failure, skip, or Recycle Bin placement

In `PostCopyItem`, `PostMoveItem`, `PostDeleteItem`, and `PostRenameItem`:

1. **Check the per-item `HRESULT` (`hrCopy` / `hrMove` / `hrDelete` / `hrRename`)**:
   - This is the result of that specific item's action (distinct from the return code of `CopyItem`/`PerformOperations`).
   - `FAILED(hr)` indicates an error (for example Win32 errors wrapped via `HRESULT_FROM_WIN32`, or Shell copy-engine codes from `sherrors.h` such as `COPYENGINE_E_SHARING_VIOLATION_SRC = 0x80270027`, `COPYENGINE_E_ACCESS_DENIED_DEST = 0x80270022`, `COPYENGINE_E_DISK_FULL = 0x80270032`, `COPYENGINE_E_DEST_SUBTREE = 0x80270009`, `COPYENGINE_E_RECYCLE_SIZE_TOO_BIG = 0x80270037`).
2. **Inspect `psiNewlyCreated` and `pszNewName`**:
   - **Copy / Move / Rename**: On success, `psiNewlyCreated` points to the resulting `IShellItem` at the destination, and `pszNewName` holds the actual final name (which may differ from the requested name if `FOF_RENAMEONCOLLISION` renamed it; see [PostCopyItem](https://learn.microsoft.com/en-us/windows/win32/api/shobjidl_core/nf-shobjidl_core-ifileoperationprogresssink-postcopyitem) and [PostMoveItem](https://learn.microsoft.com/en-us/windows/win32/api/shobjidl_core/nf-shobjidl_core-ifileoperationprogresssink-postmoveitem)).
   - **Skipped items**: If a user or policy skips a colliding item (or moves an item onto itself / into its own subtree), `hr` may be `S_OK` (or a non-fatal status) with `psiNewlyCreated == NULL`. Checking `psiNewlyCreated != NULL` plus verifying actual filesystem state distinguishes "created at destination" from "skipped".
   - **Delete**: In `PostDeleteItem`, if the item was moved to the Recycle Bin, `psiNewlyCreated` points to the new `IShellItem` inside the Recycle Bin; if the item was **permanently deleted**, `psiNewlyCreated` is `NULL` ([PostDeleteItem](https://learn.microsoft.com/en-us/windows/win32/api/shobjidl_core/nf-shobjidl_core-ifileoperationprogresssink-postdeleteitem)).
3. **Check `GetAnyOperationsAborted` and `FinishOperations` / `PerformOperations`**:
   - `PerformOperations()` can return `S_OK` even when the user or sink aborted part of the batch ([PerformOperations](https://learn.microsoft.com/en-us/windows/win32/api/shobjidl_core/nf-shobjidl_core-ifileoperation-performoperations), [GetAnyOperationsAborted](https://learn.microsoft.com/en-us/windows/win32/api/shobjidl_core/nf-shobjidl_core-ifileoperation-getanyoperationsaborted)). Always call `GetAnyOperationsAborted(&aborted)` after `PerformOperations()`.
   - Because folder merges can leave a source folder partially intact even when `hrMove` is `S_OK` or after cancellation, BareSplorer's pattern of verifying on-disk existence + file identity after `PerformOperations` returns is sound.

---

## 2. Collision handling

Flags passed to `IFileOperation::SetOperationFlags` ([SetOperationFlags](https://learn.microsoft.com/en-us/windows/win32/api/shobjidl_core/nf-shobjidl_core-ifileoperation-setoperationflags); defaults to `FOF_ALLOWUNDO | FOF_NOCONFIRMMKDIR` if never called):

| Flag | Value | Behavior on name collision |
| --- | --- | --- |
| `FOF_RENAMEONCOLLISION` | `0x0008` | Automatically generates a unique name (e.g., `name (2).ext`) instead of overwriting or prompting. |
| `FOFX_PRESERVEFILEEXTENSIONS` | `0x00200000` | Used with `FOF_RENAMEONCOLLISION`; keeps the file extension intact when inserting the suffix (`ShObjIdl_core.h:17143`). |
| `FOFX_KEEPNEWERFILE` | `0x00400000` | Automatically keeps whichever file/folder has the newer **Date Modified** without showing a confirmation prompt. |
| `FOF_NOCONFIRMATION` | `0x0010` | Answers "Yes to All" to shell confirmation prompts (overwrites colliding files and merges colliding folders silently unless overridden by `FOF_RENAMEONCOLLISION` or `FOFX_KEEPNEWERFILE`). |
| `FOF_NOCONFIRMMKDIR` | `0x0200` | Creates missing destination directories without asking. |
| `FOF_SILENT` | `0x0004` | Suppresses the Shell's progress dialog (confirmation/error dialogs still appear unless `FOF_NOCONFIRMATION` / `FOF_NOERRORUI` are also set). |

### Asking the user per conflict without the Shell's dialog

- **Limitation in `IFileOperation`**: `IFileOperationProgressSink` has **no** conflict-resolution or overwrite-prompt callback—only `Pre*` (before) and `Post*` (after). (`ITransferAdviseSink::ConfirmOverwrite` exists on `ITransferSource`/`ITransferDestination` for Shell namespace extensions, not as a sink for callers of `IFileOperation` — [ITransferAdviseSink::ConfirmOverwrite](https://learn.microsoft.com/en-us/windows/win32/api/shobjidl_core/nf-shobjidl_core-itransferadvisesink-confirmoverwrite).)
- **Consequence**: If you omit `FOF_NOCONFIRMATION` (and don't set `FOF_RENAMEONCOLLISION` or `FOFX_KEEPNEWERFILE`), `IFileOperation` displays Windows Explorer's own modal *Replace or Skip Files* dialog, which does not match BareSplorer's Bare UI (Normal/Liquid).
- **How to ask the user in BareSplorer's own UI**:
  1. **Preflight conflict scan + per-item / grouped dispatch**: Before calling `IFileOperation`, scan each destination path (including inside colliding folders recursively if offering per-file choices inside folder merges) and present BareSplorer's conflict sheet (*Replace*, *Skip*, *Keep both*, *Keep newer*, with *Apply to remaining* / preview).
  2. **Execute according to policy**:
     - Items marked **Skip**: omit from the batch (record `OPS_ITEM_SKIPPED`).
     - Items marked **Keep both**: pass `FOF_RENAMEONCOLLISION | FOFX_PRESERVEFILEEXTENSIONS` (or compute a free name beforehand with `ops_free_name` and pass `pszNewName`, checking TOCTOU).
     - Items marked **Replace**: pass `FOF_NOCONFIRMATION` (overwrites files; merges folders).
     - Mixed decisions in one user job: partition into sub-batches (or run one `IFileOperation` per collision group / item) in a single `OpsJob` worker.
  3. **Race/TOCTOU handling**: Because a new collision can appear between preflight and execution, either:
     - Re-check destination existence immediately before queuing each item; or
     - Use `CopyFile2` with `COPY_FILE_FAIL_IF_EXISTS` for ordinary local file copies where exact atomic collision detection (`ERROR_FILE_EXISTS` / `ERROR_ALREADY_EXISTS`) is needed so the worker can pause and ask the user mid-job without ever silently overwriting.

---

## 3. Cancellation

- **Programmatic cancellation from the app**: Returning any failure `HRESULT` from any `IFileOperationProgressSink` method (`Pre*`, `Post*`, `UpdateProgress`) cancels the current/subsequent pending operations ([PostCopyItem](https://learn.microsoft.com/en-us/windows/win32/api/shobjidl_core/nf-shobjidl_core-ifileoperationprogresssink-postcopyitem)).
  - `sherrors.h:38-39` defines `COPYENGINE_E_USER_CANCELLED` (`0x80270000L`) and `COPYENGINE_E_CANCELLED` (`0x80270001L`); returning `HRESULT_FROM_WIN32(ERROR_CANCELLED)` or `E_ABORT` also stops the engine.
  - **Unconfirmed**: Microsoft Learn documents that returning any error `HRESULT` cancels pending operations, but does not document the exact behavioral difference between `COPYENGINE_E_USER_CANCELLED`, `HRESULT_FROM_WIN32(ERROR_CANCELLED)`, and `E_ABORT` regarding whether `GetAnyOperationsAborted` is always set to `TRUE` (`sherrors.h` comments distinguish `COPYENGINE_E_USER_CANCELLED` vs `COPYENGINE_E_CANCELLED` "don't set the CANCELLED bit"). Keep tracking an explicit app `cancel` flag alongside `GetAnyOperationsAborted`.
- **User cancellation in Shell dialogs** (e.g., UAC or `FOF_WANTNUKEWARNING`): `PerformOperations()` may still return `S_OK`, so **always** call `IFileOperation::GetAnyOperationsAborted(&aborted)` afterwards ([GetAnyOperationsAborted](https://learn.microsoft.com/en-us/windows/win32/api/shobjidl_core/nf-shobjidl_core-ifileoperation-getanyoperationsaborted)).
- **Granularity**: `IFileOperation` checks the sink return code at `Pre*`, `Post*`, and `UpdateProgress` notifications. Items already completed before cancellation remain at the destination (a cross-volume move does not roll back already-finished items; unstarted items stay at the source).

---

## 4. Moves across volumes

- **Mechanism**:
  - **Same volume**: `IFileOperation::MoveItem` performs an atomic metadata rename/move (`MoveFile` / `TSF_NORMAL` semantics).
  - **Different volumes**: `IFileOperation` copies the item (and children recursively) to the destination volume and deletes the source only after the destination write succeeds (`TRANSFER_SOURCE_FLAGS` includes `TSF_MOVE_AS_COPY_DELETE = 0x400`, `ShObjIdl_core.h:9643`).
- **ACLs / Security descriptors**: By default, a cross-volume move causes the destination item to inherit the ACLs of its new parent folder. Pass `FOFX_MOVEACLSACROSSVOLUMES` (`0x02000000`) to `SetOperationFlags` to copy the source item's security descriptors across volumes ([SetOperationFlags](https://learn.microsoft.com/en-us/windows/win32/api/shobjidl_core/nf-shobjidl_core-ifileoperation-setoperationflags), `ShObjIdl_core.h:17147`). Conversely, `FOF_NOCOPYSECURITYATTRIBS` (`0x0800`) suppresses copying security attributes.
- **Partial failure**: If a directory move crosses volumes (or merges into an existing directory) and fails on a subset of files (e.g., sharing violation, disk full, or cancellation), already-moved files exist at the destination while failed/unreached files remain in the source directory. Post-operation disk verification is required to classify whether the top-level item completed or partially failed (as `src/ops.c:376-378` checks for `ERROR_DIR_NOT_EMPTY`).

---

## 5. Long paths (`> MAX_PATH`)

- **Win32 baseline**: Standard Win32 paths are capped at `MAX_PATH` (260 characters including NUL). Extended-length paths up to **32,767 characters** are supported by Unicode Win32 file APIs when prefixed with `\\?\` (local) or `\\?\UNC\` (network shares), which disables path normalization ([Maximum Path Length Limitation](https://learn.microsoft.com/en-us/windows/win32/fileio/maximum-file-path-limitation)).
- **Windows 10 (1607+) opt-in**: Win32 file/directory functions listed in Microsoft's docs (including `CopyFile2`, `CreateDirectoryW`, `MoveFileExW`, `DeleteFileW`, `RemoveDirectoryW`) drop `MAX_PATH` without requiring `\\?\` when **both** are true ([Maximum Path Length Limitation](https://learn.microsoft.com/en-us/windows/win32/fileio/maximum-file-path-limitation)):
  1. Registry `HKLM\SYSTEM\CurrentControlSet\Control\FileSystem\LongPathsEnabled` = `1` (DWORD), **and**
  2. The executable's application manifest includes `<ws2:longPathAware>true</ws2:longPathAware>`.
- **Windows Shell / `IFileOperation` caveats**:
  - Microsoft Learn explicitly warns that **File Explorer / the Windows Shell** has separate architectural constraints and is not covered uniformly by the Win32 `MAX_PATH` removal ([Maximum Path Length Limitation](https://learn.microsoft.com/en-us/windows/win32/fileio/maximum-file-path-limitation)).
  - `sherrors.h:73-74,103` explicitly defines `COPYENGINE_E_PATH_TOO_DEEP_SRC` (`0x8027001D`), `COPYENGINE_E_PATH_TOO_DEEP_DEST` (`0x8027001E`), and `COPYENGINE_E_RECYCLE_PATH_TOO_LONG` (`0x80270038`) for paths exceeding `MAX_PATH` inside `IFileOperation`.
  - **Unconfirmed**: Microsoft's docs for `SHCreateItemFromParsingName` and `IFileOperation` do not promise reliable support for `\\?\` prefixes or paths `> MAX_PATH` across copy/move/recycle operations (and `LongPathsEnabled` is `0` by default on user machines). In practice, `IFileOperation` frequently rejects or fails on paths `> 260` characters, and BareSplorer does not currently manifest `longPathAware`.
- **Implication for BareSplorer**: Keep `IFileOperation` for normal paths, Recycle Bin, and shell/virtual items, and fall back to Win32 `\\?\` APIs (`CopyFile2` + `CreateDirectoryW` / `MoveFileExW` / `DeleteFileW`) when source or destination paths exceed `MAX_PATH` (or add `<ws2:longPathAware>true</ws2:longPathAware>` to the manifest and still use `\\?\` so it works even when `LongPathsEnabled` is `0`).

---

## 6. `FOFX_ADDUNDORECORD` and what an app can and can't undo itself

### What `FOFX_ADDUNDORECORD` does

- `FOFX_ADDUNDORECORD` (`0x20000000`, Windows 8+) tells `IFileOperation` that the operation was user-invoked and should be pushed onto **Windows Explorer's session undo stack** (`Explorer.exe` global `Ctrl+Z` / Edit -> Undo), provided fully qualified paths are used ([SetOperationFlags](https://learn.microsoft.com/en-us/windows/win32/api/shobjidl_core/nf-shobjidl_core-ifileoperation-setoperationflags)). Microsoft designates `FOFX_ADDUNDORECORD` as preferred over `FOF_ALLOWUNDO` (`0x0040`) for undo registration in `IFileOperation` (note: for Recycle Bin deletion, `FOF_ALLOWUNDO` or `FOFX_RECYCLEONDELETE` is still used to route items to the Recycle Bin).
- **Key limitation**: Explorer's undo stack is private to `Explorer.exe`. There is **no** documented public Win32/COM API on `IFileOperation` to query, inspect, pop, or invoke Explorer's undo stack from BareSplorer itself.

### What BareSplorer CAN and CANNOT undo itself

| Operation | Can BareSplorer undo it itself? | Requirements & caveats |
| --- | --- | --- |
| **New folder** | **Yes** | Record path + `OpsId` (volume + file ID). Undo verifies identity (`ops_same`) and removes only if still empty (`RemoveDirectoryW`). |
| **Rename** | **Yes** | Record old path, new path, and `OpsId`. Undo rechecks identity at new path and checks for collision at old path before renaming back (prompts on collision). |
| **Move (same or cross-volume)** | **Yes (completed items only)** | Record per-item `(orig_dir, orig_name, dest_path, OpsId)` for items that finished. Undo rechecks `OpsId` at `dest_path`, rechecks `orig_dir` availability and collisions, and moves back. |
| **Copy** | **Yes (with safety check)** | Record `(dest_path, OpsId)` of newly created copies (not replaced files). Undo verifies `OpsId` (plus timestamp/hash if desired) before recycling/deleting the copy—if the user modified it since, warn or refuse. |
| **Delete to Recycle Bin** | **Partially / Shell-mediated** | BareSplorer gets the Recycle Bin `IShellItem` (`psiNewlyCreated`) in `PostDeleteItem` (or can enumerate `FOLDERID_RecycleBinFolder` and match `ITimeDeleted` / original path). **Unconfirmed**: whether invoking the `"undelete"` verb on `psiNewlyCreated`'s context menu (or moving `$R*` back using `$I*` metadata) is officially documented as a stable API—Microsoft does not document a dedicated `IFileOperation::RestoreFromRecycleBin` method. |
| **Permanent delete** (`Shift+Delete` or `Recycle Bin` skipped/too-big) | **No** | Data is destroyed; never offer Undo. |
| **Overwritten target on `Replace`** | **No (unless staged/recycled first)** | A direct overwrite destroys the prior destination file's bytes. To make `Replace` undoable, BareSplorer would have to move/recycle the displaced file before replacing, or mark the job non-undoable. |
| **Partial failure / merged folder** | **Partial** | Only verified `OPS_ITEM_DONE` items can be reversed; newly created parent folders are removed only if still empty and matching `OpsId`. |

---

## 7. `CopyFile2` and `CopyFile2ProgressRoutine` as the alternative

`CopyFile2` (`WinBase.h`, Windows 8+) is the modern Win32 file-copy API ([CopyFile2](https://learn.microsoft.com/en-us/windows/win32/api/winbase/nf-winbase-copyfile2)).

```c
HRESULT CopyFile2(
  PCWSTR                          pwszExistingFileName,
  PCWSTR                          pwszNewFileName,
  COPYFILE2_EXTENDED_PARAMETERS  *pExtendedParameters
);
```

### `COPYFILE2_EXTENDED_PARAMETERS` (`WinBase.h:5926-5932`)

- `dwSize`: `sizeof(COPYFILE2_EXTENDED_PARAMETERS)` (or `COPYFILE2_EXTENDED_PARAMETERS_V2` on Windows 10/11 for `dwCopyFlagsV2`, `ioDesiredSize`, `ioDesiredRate`, oplocks).
- `dwCopyFlags`:
  - `COPY_FILE_FAIL_IF_EXISTS` (`0x00000001`): fail with `ERROR_FILE_EXISTS` / `ERROR_ALREADY_EXISTS` if destination exists (relaxed only for valid restart headers when combined with `COPY_FILE_RESUME_FROM_PAUSE`).
  - `COPY_FILE_RESTARTABLE` (`0x00000002`): writes restart state into the destination file so failed copies can resume.
  - `COPY_FILE_NO_BUFFERING` (`0x00001000`): unbuffered I/O for very large files.
  - `COPY_FILE_RESUME_FROM_PAUSE` (`0x00004000`): resume from a prior `COPYFILE2_PROGRESS_PAUSE`.
  - `COPY_FILE_COPY_SYMLINK` (`0x00000800`), `COPY_FILE_REQUEST_COMPRESSED_TRAFFIC` (`0x10000000`), `COPY_FILE_ENABLE_SPARSE_COPY` (`0x20000000`), `COPY_FILE_DISABLE_SPARSE_COPY` (`0x80000000`), `COPY_FILE_ENABLE_LOW_FREE_SPACE_MODE` (`0x08000000`).
- `pfCancel`: pointer to a `BOOL` checked by `CopyFile2`; setting `*pfCancel = TRUE` from another thread aborts the copy.
- `pProgressRoutine` / `pvCallbackContext`: pointer to `CopyFile2ProgressRoutine` ([COPYFILE2_EXTENDED_PARAMETERS](https://learn.microsoft.com/en-us/windows/win32/api/winbase/ns-winbase-copyfile2_extended_parameters)).

### `CopyFile2ProgressRoutine` & `COPYFILE2_MESSAGE` (`WinBase.h:5816-5924`)

Callback signature: `COPYFILE2_MESSAGE_ACTION CALLBACK CopyFile2ProgressRoutine(const COPYFILE2_MESSAGE *pMessage, PVOID pvCallbackContext)` ([CopyFile2ProgressRoutine](https://learn.microsoft.com/en-us/windows/win32/api/winbase/nc-winbase-pcopyfile2_progress_routine), [COPYFILE2_MESSAGE](https://learn.microsoft.com/en-us/windows/win32/api/winbase/ns-winbase-copyfile2_message)).

- **`pMessage->Type` (`COPYFILE2_MESSAGE_TYPE`)**:
  - `COPYFILE2_CALLBACK_CHUNK_STARTED` (`1`): chunk copy starting (`uliChunkNumber`, `uliChunkSize`, `uliStreamSize`, `uliTotalFileSize`).
  - `COPYFILE2_CALLBACK_CHUNK_FINISHED` (`2`): chunk done (`uliStreamBytesTransferred`, `uliTotalBytesTransferred`, `dwFlags` including `COPYFILE2_MESSAGE_COPY_OFFLOAD = 1` for server-side/offload copies).
  - `COPYFILE2_CALLBACK_STREAM_STARTED` (`3`) / `COPYFILE2_CALLBACK_STREAM_FINISHED` (`4`): per NTFS alternate data stream.
  - `COPYFILE2_CALLBACK_POLL_CONTINUE` (`5`): periodic heartbeat allowing cancellation checks even when stalled.
  - `COPYFILE2_CALLBACK_ERROR` (`6`): error encountered (`Info.Error.CopyPhase` e.g. `COPYFILE2_PHASE_READ_SOURCE` / `WRITE_DESTINATION` / `SERVER_COPY`, plus `hrFailure`).
- **Return values (`COPYFILE2_MESSAGE_ACTION`)**:
  - `COPYFILE2_PROGRESS_CONTINUE` (`0`): continue.
  - `COPYFILE2_PROGRESS_CANCEL` (`1`): cancel (`CopyFile2` returns `HRESULT_FROM_WIN32(ERROR_REQUEST_ABORTED)` and **deletes** partial destination bytes).
  - `COPYFILE2_PROGRESS_STOP` (`2`): stop (`ERROR_REQUEST_ABORTED`, **keeps** partial destination bytes for resume with `COPY_FILE_RESTARTABLE`).
  - `COPYFILE2_PROGRESS_QUIET` (`3`): continue without further callbacks.
  - `COPYFILE2_PROGRESS_PAUSE` (`4`): pause the copy operation and write a restart header (verify interaction with `COPY_FILE_RESTARTABLE` / `COPY_FILE_RESUME_FROM_PAUSE` before relying on pause).

### Trade-off: `IFileOperation` vs `CopyFile2`

| Capability | `IFileOperation` | `CopyFile2` (+ Win32 tree walker) |
| --- | --- | --- |
| **Recycle Bin & Shell virtual items** | Native | No (files only) |
| **Per-operation UAC elevation prompts** | Native (`FOFX_SHOWELEVATIONPROMPT`) | No (fails `E_ACCESSDENIED`) |
| **Explorer `Ctrl+Z` stack** | Native (`FOFX_ADDUNDORECORD`) | No |
| **Long paths (`> 260` chars)** | Restricted / unreliable (`COPYENGINE_E_PATH_TOO_DEEP_*`) | Native up to 32,767 chars with `\\?\` |
| **Byte-level progress & speed** | Aggregate `UpdateProgress` only | Exact `uliTotalBytesTransferred` / `uliTotalFileSize` per chunk |
| **Mid-file cancel / pause / resume** | Between-item / coarse | Immediate per-chunk & `POLL_CONTINUE`; `STOP`/`PAUSE`/`CANCEL` |
| **Custom per-conflict UI without Shell dialogs** | Requires preflight scan + split batches | Native atomic check via `COPY_FILE_FAIL_IF_EXISTS` |
| **Cross-volume move** | Built-in copy + delete + ACL flag | App must walk tree, call `CopyFile2`, verify, then `DeleteFileW` |

A strong hybrid architecture is: use `IFileOperation` for Recycle Bin deletes and normal shell items, and either `IFileOperation` (with preflight conflicts) or a custom `CopyFile2` + `MoveFileExW` engine for transfers that need byte-level progress, pause/resume, exact per-conflict UI, or `> MAX_PATH` support.

---

## 8. OLE drag and drop & Clipboard (`CF_HDROP` / `Preferred DropEffect`) with Explorer

All OLE clipboard and drag/drop APIs require `OleInitialize(NULL)` (STA + OLE; `CoInitializeEx` alone is insufficient for `OleSetClipboard` / `DoDragDrop` / `RegisterDragDrop`).

### 8.1 Clipboard formats for file transfer

Registered formats use `RegisterClipboardFormatW(...)` (`ShlObj_core.h:1769-1790`; [Shell Clipboard Formats](https://learn.microsoft.com/en-us/windows/win32/shell/clipboard-formats)):

1. **`CF_HDROP` (`DROPFILES`)**: Predefined format (`HGLOBAL`). Header `DROPFILES { DWORD pFiles; POINT pt; BOOL fNC; BOOL fWide; }` followed by double-NUL-terminated paths (`fWide = TRUE` for UTF-16LE). Physical filesystem paths only (`DROPFILES` struct: [DROPFILES](https://learn.microsoft.com/en-us/windows/win32/api/shlobj_core/ns-shlobj_core-dropfiles)).
2. **`CFSTR_SHELLIDLIST` (`"Shell IDList Array"`, HIDA)**: `CIDA` structure (parent PIDL + child relative PIDLs). Supports virtual Shell items (Recycle Bin, Control Panel, MTP/phone folders) in addition to filesystem paths. Easily built via `SHCreateDataObject` ([SHCreateDataObject](https://learn.microsoft.com/en-us/windows/win32/api/shlobj_core/nf-shlobj_core-shcreatedataobject)) or `CIDLData_CreateFromIDArray`.
3. **`CFSTR_PREFERREDDROPEFFECT` (`"Preferred DropEffect"`)**: `HGLOBAL` holding a `DWORD` `DROPEFFECT_*` (`DROPEFFECT_COPY = 1`, `DROPEFFECT_MOVE = 2`, `DROPEFFECT_LINK = 4`).
   - **Copy**: set `DROPEFFECT_COPY` (or omit, though setting explicitly is clearer).
   - **Cut**: set `DROPEFFECT_MOVE`; do **not** delete source files on Cut—dim/mark them in the UI until a paste completes (**Delete-on-Paste**).
4. **`CFSTR_PERFORMEDDROPEFFECT` (`"Performed DropEffect"`)** & **`CFSTR_LOGICALPERFORMEDDROPEFFECT` (`"Logical Performed DropEffect"`)** & **`CFSTR_PASTESUCCEEDED` (`"Paste Succeeded"`)**: `HGLOBAL` holding a `DWORD` `DROPEFFECT_*`, sent by the **target** back to the source's `IDataObject::SetData` ([Handling Shell Data Transfer Scenarios](https://learn.microsoft.com/en-us/windows/win32/shell/target-scenario), [Shell Data Object Scenarios](https://learn.microsoft.com/en-us/windows/win32/shell/shellext-dataobject)).
5. **`CFSTR_FILEDESCRIPTORW` (`"FileGroupDescriptorW"`)** + **`CFSTR_FILECONTENTS` (`"FileContents"`)**: For **virtual files** with no local path (e.g., email attachments, archive entries). `FILEGROUPDESCRIPTORW` gives `cItems` + `FILEDESCRIPTORW[]` (names, sizes, timestamps, attributes); target requests each entry's bytes via `IDataObject::GetData` with `CFSTR_FILECONTENTS`, `FORMATETC.lindex = i`, and `TYMED_ISTREAM` / `TYMED_HGLOBAL`.

### 8.2 Cut / Copy / Paste lifecycle with Windows Explorer

#### Placing files on the clipboard (Source)

- **Win32 `SetClipboardData` (`CF_HDROP` + `Preferred DropEffect`)** vs **OLE `OleSetClipboard(pDataObject)`**:
  - `OleSetClipboard` places a live `IDataObject` on the clipboard (supporting delayed rendering, `CFSTR_FILECONTENTS`, and `IDataObject::SetData` notifications).
  - **When the source window closes**: Call `OleFlushClipboard()` before `OleUninitialize()` so Windows copies `HGLOBAL` formats (`CF_HDROP`, `CFSTR_PREFERREDDROPEFFECT`) onto the clipboard and releases the `IDataObject` pointer ([OleFlushClipboard](https://learn.microsoft.com/en-us/windows/win32/api/ole2/nf-ole2-oleflushclipboard)). Note: `OleFlushClipboard` drops delayed-rendered streams unless eagerly rendered into `HGLOBAL`, and after flushing the closed app can no longer receive `SetData` callbacks (so an app should flush `CF_HDROP` Copy selections, and be cautious with Cut/virtual streams).
  - **Copy**: Placing `CF_HDROP` + `CFSTR_PREFERREDDROPEFFECT = DROPEFFECT_COPY` (via `OleSetClipboard` + `OleFlushClipboard` or `SetClipboardData`) lets Explorer paste anywhere even after BareSplorer closes.
  - **Cut (Delete-on-Paste) & Optimized vs Unoptimized Move**:
    - Explorer reads `CFSTR_PREFERREDDROPEFFECT == DROPEFFECT_MOVE`.
    - **Optimized move** (the normal case for local `CF_HDROP` files): Explorer moves the files itself on disk (`IFileOperation::MoveItem`) and calls `IDataObject::SetData` with `CFSTR_PASTESUCCEEDED = DROPEFFECT_MOVE` (and **not** `CFSTR_PERFORMEDDROPEFFECT = DROPEFFECT_MOVE`, or sets `CFSTR_PERFORMEDDROPEFFECT` to `DROPEFFECT_NONE`/`COPY`). **The source must NOT delete the files** (they were already moved). Explorer also clears/updates clipboard state after a Cut paste.
    - **Unoptimized move** (e.g., virtual items or target that only copies bytes): Target sets **both** `CFSTR_PERFORMEDDROPEFFECT = DROPEFFECT_MOVE` and `CFSTR_PASTESUCCEEDED = DROPEFFECT_MOVE` via `IDataObject::SetData`. Only when **both** report `DROPEFFECT_MOVE` (and only if the source did not already lose the file) does the source delete the originals.
    - **Unconfirmed**: Exact `IDataObject::SetData` behavior of `SHCreateDataObject` when passed to `OleSetClipboard` for `Cut` (i.e., whether `SHCreateDataObject` exposes a hook or if BareSplorer should wrap `IDataObject` to observe `CFSTR_PASTESUCCEEDED` / `CFSTR_PERFORMEDDROPEFFECT` to un-dim/remove cut state in BareSplorer's UI). Wrapping `IDataObject` (or delegating to an inner `SHCreateDataObject` and intercepting `SetData`) gives full control.

#### Pasting files from Explorer (Target)

1. Call `OleGetClipboard(&pDataObj)` ([OleGetClipboard](https://learn.microsoft.com/en-us/windows/win32/api/ole2/nf-ole2-olegetclipboard)).
2. Check `CFSTR_PREFERREDDROPEFFECT`: if `DROPEFFECT_MOVE` is set (and `DROPEFFECT_MOVE` is valid for the destination), perform a move; otherwise perform a copy.
3. Extract items in priority order:
   - `CF_HDROP` (or `CFSTR_SHELLIDLIST` for shell items if supported);
   - Otherwise `CFSTR_FILEDESCRIPTORW` + `CFSTR_FILECONTENTS` (virtual files: stream each `lindex` into destination via `IStream`).
4. Report back to `pDataObj->SetData`:
   - If BareSplorer moved local `CF_HDROP` files directly on disk (**optimized move**): call `SetData` with `CFSTR_PASTESUCCEEDED = DROPEFFECT_MOVE` (and `CFSTR_LOGICALPERFORMEDDROPEFFECT = DROPEFFECT_MOVE`), **not** `CFSTR_PERFORMEDDROPEFFECT = DROPEFFECT_MOVE`, so the source does not double-delete; then clear/refresh the clipboard if the move succeeded (as Explorer does for Cut) so pasting a second time cannot re-run on missing paths.
   - If BareSplorer copied bytes from virtual streams (`CFSTR_FILECONTENTS`) for a Cut: call `SetData` with `CFSTR_PERFORMEDDROPEFFECT = DROPEFFECT_MOVE` and `CFSTR_PASTESUCCEEDED = DROPEFFECT_MOVE` so the source deletes its cut virtual items.
   - If the paste was **canceled or failed**, do **not** report `DROPEFFECT_MOVE` / `CFSTR_PASTESUCCEEDED` (leave source intact).

### 8.3 OLE Drag and Drop (`DoDragDrop`, `IDropSource`, `IDropTarget`)

- **Source side**:
  1. Build `IDataObject` (`CF_HDROP` + `CFSTR_SHELLIDLIST`, optional `CFSTR_FILECONTENTS` for archives, plus `IDragSourceHelper` from `CLSID_DragDropHelper` for Shell drag ghosts/thumbnails — [IDragSourceHelper](https://learn.microsoft.com/en-us/windows/win32/api/shobjidl_core/nn-shobjidl_core-idragsourcehelper)).
  2. Implement `IDropSource` (`QueryContinueDrag` checks `MK_LBUTTON`/`MK_RBUTTON` and `fEscapePressed` -> `DRAGDROP_S_DROP` / `DRAGDROP_S_CANCEL` / `S_OK`; `GiveFeedback` returns `DRAGDROP_S_USEDEFAULTCURSORS`) ([IDropSource](https://learn.microsoft.com/en-us/windows/win32/api/oleidl/nn-oleidl-idropsource)).
  3. Optionally implement `IDataObjectAsyncCapability` (`SetAsyncMode(VARIANT_TRUE)` / `StartOperation` / `EndOperation`) so long drops run on a worker thread without blocking the drag source UI ([IDataObjectAsyncCapability](https://learn.microsoft.com/en-us/windows/win32/api/shldisp/nn-shldisp-idataobjectasynccapability)).
  4. Call `DoDragDrop(pDataObj, pDropSource, DROPEFFECT_COPY | DROPEFFECT_MOVE | DROPEFFECT_LINK, &dwEffect)` ([DoDragDrop](https://learn.microsoft.com/en-us/windows/win32/api/ole2/nf-ole2-dodragdrop)). Check `dwEffect` AND `CFSTR_PERFORMEDDROPEFFECT` / `CFSTR_LOGICALPERFORMEDDROPEFFECT` on `pDataObj` so an optimized move by Explorer is never double-deleted.
- **Target side**:
  1. Register the window via `RegisterDragDrop(hwnd, pDropTarget)` (and `RevokeDragDrop(hwnd)` before window destruction) ([RegisterDragDrop](https://learn.microsoft.com/en-us/windows/win32/api/ole2/nf-ole2-registerdragdrop), [IDropTarget](https://learn.microsoft.com/en-us/windows/win32/api/oleidl/nn-oleidl-idroptarget)).
  2. In `DragEnter` / `DragOver`, check formats (`CF_HDROP`, `CFSTR_FILEDESCRIPTORW`, `CFSTR_SHELLIDLIST`), determine default effect from Explorer conventions (same drive -> `DROPEFFECT_MOVE`, different drive -> `DROPEFFECT_COPY`, modified by `Ctrl` = copy, `Shift` = move, `Alt` = link, masked by `grfKeyState` and `*pdwEffect` allowed effects), and forward calls to `IDropTargetHelper` (`CLSID_DragDropHelper`) so Windows renders the drag image and tooltip ([IDropTargetHelper](https://learn.microsoft.com/en-us/windows/win32/api/shobjidl_core/nn-shobjidl_core-idroptargethelper)).
  3. In `Drop`, inspect `IDataObjectAsyncCapability` if present (if async is supported, `AddRef` `pDataObj`, call `StartOperation`, hand off transfer to a worker thread, and call `EndOperation` on completion), execute the transfer, and report `CFSTR_PERFORMEDDROPEFFECT` / `CFSTR_LOGICALPERFORMEDDROPEFFECT` via `pDataObj->SetData`.

---

## 9. Summary of unconfirmed behaviors (verify empirically)

1. **`IFileOperationProgressSink` child notifications**: Exact conditions under which `PreMoveItem`/`PostMoveItem` and `PreDeleteItem`/`PostDeleteItem` fire for recursive children (same-volume folder move vs cross-volume move vs folder merge vs Recycle Bin).
2. **`IFileOperation` long paths (`> 260` chars)**: Exact behavior of `SHCreateItemFromParsingName` + `IFileOperation` with `\\?\` paths and with `LongPathsEnabled=1` + `<ws2:longPathAware>true</ws2:longPathAware>` across Copy, Move, and Recycle Bin delete.
3. **Cancellation `HRESULT` variants in sinks**: Whether `COPYENGINE_E_USER_CANCELLED` (`0x80270000`), `HRESULT_FROM_WIN32(ERROR_CANCELLED)`, and `E_ABORT` behave identically with respect to `IFileOperation::GetAnyOperationsAborted` and `FinishOperations(hrResult)`.
4. **`CopyFile2` `COPYFILE2_PROGRESS_PAUSE` + `COPY_FILE_RESTARTABLE`**: Verify exact interaction between `COPY_FILE_RESTARTABLE` and `COPYFILE2_PROGRESS_PAUSE` / `COPY_FILE_RESUME_FROM_PAUSE`.
5. **Recycle Bin programmatic restore**: Whether Shell context-menu `"undelete"` on `psiNewlyCreated` (`PostDeleteItem`) works reliably across drives/policies for app-driven Undo.
6. **`SHCreateDataObject` + `SetData` for Cut notifications**: Whether `SHCreateDataObject` forwards or exposes `CFSTR_PASTESUCCEEDED` / `CFSTR_PERFORMEDDROPEFFECT` without wrapping `IDataObject`.

---

## 10. References (Microsoft Learn & Windows SDK `10.0.26100.0`)

- `IFileOperation`: https://learn.microsoft.com/en-us/windows/win32/api/shobjidl_core/nn-shobjidl_core-ifileoperation
- `IFileOperation::SetOperationFlags`: https://learn.microsoft.com/en-us/windows/win32/api/shobjidl_core/nf-shobjidl_core-ifileoperation-setoperationflags
- `IFileOperation::CopyItem`: https://learn.microsoft.com/en-us/windows/win32/api/shobjidl_core/nf-shobjidl_core-ifileoperation-copyitem
- `IFileOperation::MoveItem`: https://learn.microsoft.com/en-us/windows/win32/api/shobjidl_core/nf-shobjidl_core-ifileoperation-moveitem
- `IFileOperation::DeleteItem`: https://learn.microsoft.com/en-us/windows/win32/api/shobjidl_core/nf-shobjidl_core-ifileoperation-deleteitem
- `IFileOperation::PerformOperations`: https://learn.microsoft.com/en-us/windows/win32/api/shobjidl_core/nf-shobjidl_core-ifileoperation-performoperations
- `IFileOperation::GetAnyOperationsAborted`: https://learn.microsoft.com/en-us/windows/win32/api/shobjidl_core/nf-shobjidl_core-ifileoperation-getanyoperationsaborted
- `IFileOperationProgressSink`: https://learn.microsoft.com/en-us/windows/win32/api/shobjidl_core/nn-shobjidl_core-ifileoperationprogresssink
- `IFileOperationProgressSink::PostCopyItem`: https://learn.microsoft.com/en-us/windows/win32/api/shobjidl_core/nf-shobjidl_core-ifileoperationprogresssink-postcopyitem
- `IFileOperationProgressSink::PostMoveItem`: https://learn.microsoft.com/en-us/windows/win32/api/shobjidl_core/nf-shobjidl_core-ifileoperationprogresssink-postmoveitem
- `IFileOperationProgressSink::PostDeleteItem`: https://learn.microsoft.com/en-us/windows/win32/api/shobjidl_core/nf-shobjidl_core-ifileoperationprogresssink-postdeleteitem
- `ITransferAdviseSink::ConfirmOverwrite`: https://learn.microsoft.com/en-us/windows/win32/api/shobjidl_core/nf-shobjidl_core-itransferadvisesink-confirmoverwrite
- `SHCreateItemFromParsingName`: https://learn.microsoft.com/en-us/windows/win32/api/shobjidl_core/nf-shobjidl_core-shcreateitemfromparsingname
- Maximum Path Length Limitation: https://learn.microsoft.com/en-us/windows/win32/fileio/maximum-file-path-limitation
- `CopyFile2`: https://learn.microsoft.com/en-us/windows/win32/api/winbase/nf-winbase-copyfile2
- `COPYFILE2_EXTENDED_PARAMETERS`: https://learn.microsoft.com/en-us/windows/win32/api/winbase/ns-winbase-copyfile2_extended_parameters
- `COPYFILE2_MESSAGE`: https://learn.microsoft.com/en-us/windows/win32/api/winbase/ns-winbase-copyfile2_message
- `CopyFile2ProgressRoutine`: https://learn.microsoft.com/en-us/windows/win32/api/winbase/nc-winbase-pcopyfile2_progress_routine
- Shell Clipboard Formats: https://learn.microsoft.com/en-us/windows/win32/shell/clipboard-formats
- Handling Shell Data Transfer Scenarios: https://learn.microsoft.com/en-us/windows/win32/shell/target-scenario
- Shell Data Object Scenarios: https://learn.microsoft.com/en-us/windows/win32/shell/shellext-dataobject
- `DROPFILES`: https://learn.microsoft.com/en-us/windows/win32/api/shlobj_core/ns-shlobj_core-dropfiles
- `SHCreateDataObject`: https://learn.microsoft.com/en-us/windows/win32/api/shlobj_core/nf-shlobj_core-shcreatedataobject
- `OleSetClipboard` / `OleGetClipboard` / `OleFlushClipboard`: https://learn.microsoft.com/en-us/windows/win32/api/ole2/nf-ole2-olesetclipboard, https://learn.microsoft.com/en-us/windows/win32/api/ole2/nf-ole2-olegetclipboard, https://learn.microsoft.com/en-us/windows/win32/api/ole2/nf-ole2-oleflushclipboard
- `DoDragDrop` / `RegisterDragDrop`: https://learn.microsoft.com/en-us/windows/win32/api/ole2/nf-ole2-dodragdrop, https://learn.microsoft.com/en-us/windows/win32/api/ole2/nf-ole2-registerdragdrop
- `IDropSource` / `IDropTarget`: https://learn.microsoft.com/en-us/windows/win32/api/oleidl/nn-oleidl-idropsource, https://learn.microsoft.com/en-us/windows/win32/api/oleidl/nn-oleidl-idroptarget
- `IDragSourceHelper` / `IDropTargetHelper`: https://learn.microsoft.com/en-us/windows/win32/api/shobjidl_core/nn-shobjidl_core-idragsourcehelper, https://learn.microsoft.com/en-us/windows/win32/api/shobjidl_core/nn-shobjidl_core-idroptargethelper
- `IDataObjectAsyncCapability`: https://learn.microsoft.com/en-us/windows/win32/api/shldisp/nn-shldisp-idataobjectasynccapability
