# macOS port: Windows calls and their macOS equivalents

Milestone 6 puts each Windows call of Conqueror behind a small C interface in `src/plat/`. The calls in this note
now live in the files that the tables name, and they will move into `src/plat/`, one subsystem at a time. Milestone
17 adds a macOS implementation of the same interface. This note lists each Win32, COM and Shell call in `src/`
(with `src/arc/`, `src/play/` and `src/plat/win/apps/vlc_helper.c`) and the installer, by subsystem. For each call, it gives the
macOS equivalent and the features that have no equivalent.

Scope and rules for this note:

- The inventory comes from a search of the source for Win32, COM and Shell names. Line numbers are not given,
  because other work changes `src/` at the same time.
- Bare owns the window, the drawn output, the input and accessibility (`NSAccessibility` on macOS). This note lists
  window calls only where Conqueror makes its own windows (`play/play.c`, `vlc_helper.c`).
- The target is macOS 14 and later, on Apple silicon and Intel (PRODUCT_SPEC, "Cross-platform (macOS last)").
- Links go to Apple documentation. Each link was checked when this note was written. The full list is at the end.

## 1. Paths, text and time

Windows paths are UTF-16. macOS paths are UTF-8 bytes. The platform interface must accept UTF-8 paths.

| Win32 call(s) | File(s) | macOS equivalent | Notes |
|---|---|---|---|
| `MultiByteToWideChar`, `WideCharToMultiByte` | `fs.c`, `util.c`, `query.c`, `goz.c`, `play/*.c`, `vlc_helper.c` | None needed: paths are UTF-8 | APFS keeps the normalization form of a name but compares names without regard to it. HFS+ stores names in NFD. Normalize to one form before a hash key or a compare. |
| `\\?\` long paths (`path_for_api`), `GetFullPathNameW` | `util.c`, `vlc_helper.c` | `realpath`, `openat` and other `*at` calls | `PATH_MAX` is 1024 bytes. For deeper trees, open each folder and use fd-relative calls. |
| `CompareStringOrdinal`, `CharLowerBuffW` | `util.c`, `fs.c`, `rename.c`, `arcpath.c`, `search_roots.c`, `history.c`, `views.c`, `watch.c`, `sizes.c`, `pins.c`, `media.c` | [`CFStringCompare`][cfstringcompare] with `kCFCompareCaseInsensitive`; `CFStringFold` | APFS is case-insensitive by default, but a volume can be case-sensitive. Read [`volumeSupportsCaseSensitiveNamesKey`][casekey] for each volume. |
| `LCMapStringEx` (`LCMAP_SORTKEY`, `SORT_DIGITSASNUMBERS`) | `fs.c`, `rename.c` | [`localizedStandardCompare`][stdcompare] (the Finder order); `CFStringCompare` with `kCFCompareNumerically` and `kCFCompareLocalized` | macOS has no public sort-key API. Compare pairs at sort time, or keep a cache of sort ranks. |
| `GetLocalTime`, `FileTimeToLocalFileTime`, `FileTimeToSystemTime`, `SystemTimeToFileTime`, `TzSpecificLocalTimeToSystemTime`, `GetSystemTimeAsFileTime`, `GetSystemTimePreciseAsFileTime`, `CompareFileTime` | `util.c`, `query.c`, `tabs.c`, `db.c`, `ui_chrome.c`, `ui_home.c`, `ui_panels.c`, `main.c`, `posters.c` | `clock_gettime(CLOCK_REALTIME)`, `localtime_r`, `timegm`, `mktime` | Keep one internal time unit (for example nanoseconds since 1970). Convert `FILETIME` only in the Windows layer. |
| `GetDateFormatEx`, `GetTimeFormatEx` | `util.c`, `ui_panels.c` | [`CFDateFormatter`][cfdateformatter] | Use the user's locale, as on Windows. |
| `GetEnvironmentVariableW`, `ExpandEnvironmentStringsW`, `GetEnvironmentStringsW` | `addr.c`, `db.c`, `fs.c`, `player.c`, `main.c`, `play/opts.c` | `getenv`, `environ` | `%VAR%` expansion has no equivalent. Expand `~` and `$VAR` in the address bar instead. |
| `FormatMessageW`, `GetLastError` | many files | `errno`, `strerror` | Keep error codes in a platform-neutral enum at the interface. |
| `GetModuleFileNameW`, `GetCommandLineW`, `CommandLineToArgvW` | `main.c`, `arc.c`, `fs.c`, `player.c`, `arc/worker.c`, `play/*.c`, `vlc_helper.c` | `_NSGetExecutablePath`, `NSBundle`, `argv` | macOS gives `argv` directly. Helpers live inside the app bundle (see section 17). |
| `CoCreateGuid`, `StringFromGUID2`, `CLSIDFromString` | `main.c`, `ops.c`, `posters.c`, `clipboard_files.c` | [`NSUUID`][nsuuid], `uuid_generate` | Used for job and token names only. |
| `SecureZeroMemory` | `arcview.c`, `ui_arc.c`, `arc/*` | `memset_s` | Clears passwords. |

## 2. Enumeration and volumes

| Win32 call(s) | File(s) | macOS equivalent | Notes |
|---|---|---|---|
| `GetFileInformationByHandleEx` (`FileIdBothDirectoryInfo`, `FileIdBothDirectoryRestartInfo`) | `fs.c` | [`getattrlistbulk`][getattrlistbulk] with `ATTR_CMN_NAME`, `ATTR_CMN_OBJTYPE`, `ATTR_CMN_FILEID`, `ATTR_CMN_MODTIME`, `ATTR_FILE_DATALENGTH` | One call fills a buffer with many entries and their attributes, as on Windows. Use a large buffer: Apple's forum reports problems with small buffers on macOS 15 ([thread][bulkthread]). |
| `FindFirstFileExW` (`FindExInfoBasic`, `FIND_FIRST_EX_LARGE_FETCH`), `FindNextFileW`, `FindClose`, `FindFirstFileW` | `fs.c`, `catalog.c`, `dirsize.c`, `addr.c`, `shell_recent.c`, `posters.c`, `util.c`, `arc/engine.c`, `arc/journal.c`, `play/play.c` | `getattrlistbulk`; `opendir` and `readdir` for small lists | `FindExSearchLimitToDirectories` (`addr.c`) has no equivalent. Filter on `ATTR_CMN_OBJTYPE`. |
| Recursive walks with the same calls | `dirsize.c`, `catalog.c`, `fs.c` (search walk), `arc/engine.c` | [`fts`][fts] with `FTS_PHYSICAL` and `FTS_XDEV`, or `getattrlistbulk` on each folder | `fts` does not follow links with `FTS_PHYSICAL`. |
| `GetFileAttributesW`, `GetFileAttributesExW` | most files | `lstat`, `stat`, [`getattrlist`][getattrlist] | |
| `FILE_ATTRIBUTE_HIDDEN` | `fs.c` | `UF_HIDDEN` in `st_flags` ([`chflags`][chflags]), and names that start with "." | Finder hides both. |
| `FILE_ATTRIBUTE_REPARSE_POINT`, `IsReparseTagNameSurrogate` | `fs.c`, `dirsize.c`, `catalog.c`, `arc/engine.c`, `clipboard_files.c` | `S_ISLNK`, `VLNK`; a change of `st_dev` for a mount point | Junctions and NTFS mount folders have no equivalent. macOS has symbolic links and system firmlinks only. |
| `GetLogicalDrives`, `GetDriveTypeW` | `shell.c`, `db.c`, `sizes.c` | [`mountedVolumeURLs`][mountedvolumes], [`getfsstat`][getfsstat], [`volumeIsLocalKey`][volumelocal], [`didMountNotification`][didmount] | Drive letters have no equivalent. `db.c` uses `DRIVE_REMOTE` to find a network database: use `MNT_LOCAL` from [`statfs`][statfs]. |
| `GetDiskFreeSpaceExW` | `shell.c`, `arc/engine.c` | [`volumeAvailableCapacityForImportantUsageKey`][capacity], `statfs` | |
| `GetVolumePathNameW` | `ui_dnd.c` | `statfs` (`f_mntonname`) | Gives the volume of a path for the copy-or-move rule. |
| `SetErrorMode(SEM_FAILCRITICALERRORS)` | `shell.c`, `arc/worker.c` | None needed | macOS shows no "insert disk" dialog for a call. |
| `GetFinalPathNameByHandleW` | `arcpath.c` | `fcntl(F_GETPATH)` ([`fcntl`][fcntl]) | |

## 3. File identity

| Win32 call(s) | File(s) | macOS equivalent | Notes |
|---|---|---|---|
| `GetFileInformationByHandle` (`dwVolumeSerialNumber`, `nFileIndexHigh`, `nFileIndexLow`) | `catalog.c`, `clipboard_files.c`, `fs.c`, `ops.c`, `watch.c` | `fstat` (`st_dev`, `st_ino`); `ATTR_CMN_FILEID` | `st_dev` can change between boots for removable media. Store the volume UUID with the inode number. |
| `GetFileInformationByHandleEx` (`FileIdInfo`, 128-bit ID) | `catalog.c` | [`fileResourceIdentifierKey`][fileid], [`volumeIdentifierKey`][volumeid], `ATTR_VOL_UUID` | APFS file IDs are 64-bit. |
| `CreateFileW` with `FILE_FLAG_BACKUP_SEMANTICS`, `FILE_FLAG_OPEN_REPARSE_POINT` | `fs.c`, `clipboard_files.c`, `search_roots.c`, `arcpath.c` | [`open`][open] with `O_DIRECTORY`, `O_NOFOLLOW` or `O_SYMLINK`, `O_CLOEXEC` | |
| Hard links (same index, two names) | `catalog.c`, `watch.c` | Same inode, `st_nlink > 1` | APFS does not permit hard links to folders. |
| Short 8.3 names | not used | None | No equivalent. Nothing to port. |

## 4. Folder watcher

| Win32 call(s) | File(s) | macOS equivalent | Notes |
|---|---|---|---|
| `FindFirstChangeNotificationW`, `FindNextChangeNotification`, `FindCloseChangeNotification` (one folder) | `fs.c` | `kqueue` with `EVFILT_VNODE` and `NOTE_WRITE` on the folder fd ([`kqueue`][kqueue]); or [FSEvents][fsevents] | `kqueue` needs one open fd for each folder. That is correct for the one visible folder of each tab. |
| `FindFirstChangeNotificationW` with subtree `TRUE` | `catalog.c` | [FSEvents][fsevents] (`FSEventStreamCreate`) | One stream covers a whole tree, with no fd for each folder. |
| `ReadDirectoryChangesW` (recursive, with names, overlapped I/O, `CancelIoEx`) | `sizes.c` | FSEvents with `kFSEventStreamCreateFlagFileEvents` and a [dispatch queue][dispatch] | FSEvents can join events. When it sets `kFSEventStreamEventFlagMustScanSubDirs`, scan the tree again. FSEvents keeps event IDs, so a later run can ask for changes "since" an ID. Windows has no such history. |
| `RegOpenKeyExW`, `RegEnumKeyExW` (`SyncRootManager`, to find cloud folders) | `sizes.c` | [File Provider][fileprovider] domains; [`ubiquitousItemDownloadingStatusKey`][ubiq]; `SF_DATALESS` in `st_flags` | Do not count or read dataless files: a read downloads them. |

Changes that other computers make on SMB or NFS volumes do not come through FSEvents or `kqueue`. Keep the
refresh on focus that Conqueror uses for network folders on Windows. The [FSEvents guide][fseventsguide] describes
the stream flags.

## 5. File operations

| Win32 call(s) | File(s) | macOS equivalent | Notes |
|---|---|---|---|
| `IFileOperation` (`CopyItem`, `MoveItem`, `PerformOperations`, `SetOperationFlags`), `CoCreateInstance(CLSID_FileOperation)` | `ops.c` | [`copyfile`][copyfile] with `COPYFILE_ALL`, `COPYFILE_RECURSIVE`, `COPYFILE_CLONE`; [`rename`][rename] or `renamex_np(RENAME_EXCL)` for a move on one volume; [`FileManager.copyItem`][copyitem] | `COPYFILE_CLONE` makes an APFS clone when it can ([APFS][apfs], [`clonefile`][clonefile]). A move to another volume is a copy, then a delete. |
| `IFileOperationProgressSink` (`Advise`, `Unadvise`) | `ops.c` | The `copyfile` status callback (`COPYFILE_STATE_STATUS_CB`) | The callback gives bytes and items. It can stop the copy. |
| `FOF_RENAMEONCOLLISION`, `FOF_NOCONFIRMATION`, conflict UI | `ops.c` | `renamex_np(RENAME_EXCL)`, `O_EXCL`, Conqueror's own conflict panel | macOS has no shell conflict dialog for apps. Conqueror must show its own. |
| `FOFX_ADDUNDORECORD`, `FOF_ALLOWUNDO` | `ops.c` | None | No equivalent. The Explorer undo list does not exist on macOS. Keep Conqueror's own undo if one is added. |
| Shell elevation prompt inside `IFileOperation` | `ops.c` | None for normal apps | macOS gives no "Continue as administrator" for a third-party copy. Show the error and the folder permissions. |
| `CreateFileW`, `ReadFile`, `WriteFile`, `SetEndOfFile`, `SetFilePointerEx`, `GetFileSizeEx` | `ops.c`, `clipboard_files.c`, `ui_panels.c`, `arc/engine.c`, `arc/journal.c` | `open`, `read`, `write`, `ftruncate`, `lseek`, `fstat` | |
| `FlushFileBuffers` | `ops.c`, `clipboard_files.c`, `arc/*.c`, `vlc_helper.c` | `fcntl(F_FULLFSYNC)` | [`fsync`][fsync] does not flush the drive cache on macOS. |
| `SetFileInformationByHandle(FileRenameInfo)` | `ops.c` | `renameat`, `renameatx_np` | |
| `SetFileInformationByHandle(FileDispositionInfo)` (delete on close) | `ops.c`, `clipboard_files.c` | [`unlink`][unlink] while the file is open | The semantics differ: the name goes at once, and the data stays until the last close. |
| `MoveFileExW`, `MoveFileW` | `ops.c`, `db.c`, `posters.c`, `arc/engine.c`, `arc/journal.c`, `play/opts.c` | `rename` | `rename` replaces the target on one volume. It fails with `EXDEV` across volumes. |
| `CreateDirectoryW`, `SHCreateDirectoryExW` | `ops.c`, `db.c`, `posters.c`, `ui_arc.c`, `arc/*.c`, `play/opts.c` | `mkdir`; [`createDirectory(at:withIntermediateDirectories:)`][mkdirp] | |
| `DeleteFileW`, `RemoveDirectoryW` | `db.c`, `posters.c`, `ui_arc.c`, `arc/*.c` | `unlink`, `rmdir` | |
| `SHFileOperationW(FO_DELETE, FOF_NO_UI)` (temporary folders) | `ui_arc.c` | [`removefile`][removefile] with `REMOVEFILE_RECURSIVE` | |
| `SetFileAttributesW`, `SetFileTime` | `arc/engine.c`, `arc/journal.c` | `chmod`, `chflags`, `futimens`, `setattrlist` | |
| `GetTempPathW` | `fs.c`, `clipboard_files.c`, `ui_arc.c`, `arc/engine.c` | `confstr(_CS_DARWIN_USER_TEMP_DIR)`, `NSTemporaryDirectory` | The folder is private to the user. |
| Alternate data streams (`:Zone.Identifier`) | `arc/engine.c` never makes them | Extended attributes ([`getxattr`][getxattr]); `com.apple.quarantine` | ADS have no equivalent. `copyfile` with `COPYFILE_XATTR` copies extended attributes. Put `com.apple.quarantine` on files that come from a quarantined archive, as Archive Utility does. |

## 6. Recycle Bin

| Win32 call(s) | File(s) | macOS equivalent | Notes |
|---|---|---|---|
| `IFileOperation_DeleteItem` with `FOFX_RECYCLEONDELETE`, `FOF_ALLOWUNDO` | `ops.c` | [`FileManager.trashItem(at:resultingItemURL:)`][trashitem]; [`NSWorkspace.recycle`][recycle] | Each volume has its own `.Trashes` folder. |
| `FOF_WANTNUKEWARNING` (no Recycle Bin on the volume) | `ops.c` | `trashItem` fails on volumes with no Trash (most network volumes) | Ask the user before a permanent delete, as on Windows. |
| Permanent delete (`ui_ops_delete(permanent)`) | `ops.c`, `ui_ops.c` | `removefile` | |
| Explorer "Restore" | not used | Finder "Put Back" | Finder can fail to show Put Back for items that `trashItem` moved. Test this on macOS 14 and later. Apple Events to Finder give Put Back, but need the Automation permission ([`NSAppleEventsUsageDescription`][appleevents]). |

## 7. Clipboard

| Win32 call(s) | File(s) | macOS equivalent | Notes |
|---|---|---|---|
| `OpenClipboard`, `EmptyClipboard`, `SetClipboardData(CF_HDROP)`, `GetClipboardData`, `CloseClipboard`, `GlobalAlloc`, `GlobalLock` | `clip.c`, `shell.c` | [`NSPasteboard.general`][nspasteboard] with `writeObjects` of `NSURL` ([`fileURL`][fileurltype]) | Call `NSPasteboard` on the main thread. |
| `SetClipboardData(CF_UNICODETEXT)` (copy path) | `shell.c` | `NSPasteboard` with `NSPasteboardTypeString` | |
| `OleSetClipboard`, `OleGetClipboard`, `OleIsCurrentClipboard`, `OleFlushClipboard`, `SHCreateDataObject`, `SHCreateShellItemArrayFromIDLists`, `SHParseDisplayName` | `clip.c`, `clipboard_files.c` | `NSPasteboard`; `NSPasteboardItem` | |
| `GetClipboardSequenceNumber`, `IsClipboardFormatAvailable` | `clip.c`, `clipboard_files.c` | `changeCount`, `canReadObject(forClasses:)` | |
| `RegisterClipboardFormatW(CFSTR_PREFERREDDROPEFFECT)`, `CFSTR_PERFORMEDDROPEFFECT`, `CFSTR_PASTESUCCEEDED` (Cut and Paste) | `clip.c` | A private pasteboard type for Conqueror to Conqueror | No equivalent across apps. Finder does not cut files. It copies, and Option-Command-V moves. |
| `CFSTR_FILEDESCRIPTORW`, `CFSTR_FILECONTENTS` (virtual files), `CoMarshalInterThreadInterfaceInStream` | `clipboard_files.c` | [`NSFilePromiseReceiver`][promisereceiver] | File promises come mostly from drag and drop. A pasteboard rarely holds them. |
| `CF_BITMAP` to PNG: `CopyImage`, `CreateStreamOnHGlobal`, `IWICImagingFactory_CreateEncoder` | `clip.c` | Read `public.png` or `public.tiff`; write PNG with [`CGImageDestination`][cgimagedest] or [`NSBitmapImageRep`][bitmaprep] | |

## 8. Drag and drop

Bare owns the `NSView`. Bare must give Conqueror hooks for drag source and drop target events. That work belongs
in the Bare repository.

| Win32 call(s) | File(s) | macOS equivalent | Notes |
|---|---|---|---|
| `RegisterDragDrop`, `RevokeDragDrop`, `IDropTarget` | `ui_dnd.c` | [`NSDraggingDestination`][dragdest] on Bare's view, `registerForDraggedTypes` | |
| `CLSID_DragDropHelper`, `IDropTargetHelper` (drag images) | `ui_dnd.c` | `NSDraggingItem` images; the system draws them | |
| `SHDoDragDrop`, `SHCreateDataObject` | `ui_dnd.c` | [`beginDraggingSession(with:event:source:)`][begindrag], [`NSDraggingSession`][dragsession], [`NSDraggingSource`][dragsource] | |
| `DROPEFFECT_COPY`, `DROPEFFECT_MOVE`, `DROPEFFECT_LINK`; `GetAsyncKeyState` | `ui_dnd.c`, `ui_nav.c` | `NSDragOperation` copy, move, link; `NSEvent.modifierFlags` | Finder keys differ: Option copies, Command moves, Option-Command makes an alias. The same-volume rule (move) and the other-volume rule (copy) are the same as on Windows. |
| Drag of items that are not files yet (archive entries) | `ui_dnd.c`, `ui_arc.c` | [`NSFilePromiseProvider`][promiseprovider] | |
| `EnumThreadWindows`, `GetClassNameW`, `ScreenToClient`, `GetCursorPos`, `PostMessageW` | `ui_dnd.c` | None needed | These track the pointer across Win32 windows. AppKit gives the location in each event. |
| `ShellExecuteExW` after a drop | `ui_dnd.c` | [`NSWorkspace.open`][openwith] | |

## 9. Shell menus and shell actions

| Win32 call(s) | File(s) | macOS equivalent | Notes |
|---|---|---|---|
| `IShellFolder_GetUIObjectOf`, `IContextMenu`, `IContextMenu2`, `IContextMenu3`, `QueryContextMenu`, `InvokeCommand`, `GetCommandString`, `SHBindToParent`, `SHBindToObject`, `ILFindLastID`, `CreatePopupMenu`, `TrackPopupMenuEx`, `SetWindowSubclass`, `DefSubclassProc` | `shell_menu.c` | None for other apps' items. Build the menu with [`NSMenu`][nsmenu]. | Explorer shell context menu handlers have no equivalent. [Finder Sync][findersync] extensions show only in Finder. Offer the [Services][services] menu and the [Share menu][sharing] instead. |
| `RegOpenKeyExW` (`ModernSharing` handler check) | `shell_menu.c` | [`NSSharingServicePicker`][sharing] | |
| `SHObjectProperties` (Properties dialog) | `shell_menu.c` | None | No public API opens the Finder "Get Info" window. Use Apple Events to Finder (Automation permission), or show Conqueror's own info panel. |
| `ShellExecuteW`, `ShellExecuteExW` ("open") | `ui_context.c`, `ui_home.c`, `ui_dnd.c`, `addr.c`, `ui_getplayer.c`, `play/ui.c` | [`NSWorkspace.open`][openwith]; [Launch Services][launchservices] | |
| `AssocQueryStringW` (default app for a type) | `player.c` | [`urlForApplication(toOpen:)`][urlforapp] | |
| "Open with" list | `shell_menu.c` | [`urlsForApplications(toOpen:)`][urlsforapps], then [`open(_:withApplicationAt:configuration:)`][openwith] | |
| `explorer.exe /select,` ("show in folder") | `play/ui.c` | [`activateFileViewerSelecting`][reveal], [`selectFile`][selectfile] | |
| `ShellExecuteW(wt.exe)`, `ShellExecuteW(cmd.exe)` (terminal here) | `ui_context.c` | `NSWorkspace.open` of the folder with the Terminal app (`com.apple.Terminal`) | |
| `CreateProcessW` of `Code.exe`, `GetBinaryTypeW` | `shell.c` | `NSWorkspace.open` with the bundle ID `com.microsoft.VSCode` | `GetBinaryTypeW` is not needed. |
| `IFileOpenDialog` (`SetOptions`, `SetFolder`, `Show`, `GetResults`) | `shell.c` | [`NSOpenPanel`][openpanel] | In a sandbox, a folder that the user selects here becomes readable (see "Sandbox"). |
| `ShellExecuteExW`, `SearchPathW`, `RegGetValueW(App Paths)`, `CreateProcessW` (commands in the address bar) | `addr.c` | `NSWorkspace.open`, [`posix_spawn`][posixspawn] | App Paths has no equivalent. An app that Finder starts gets a short `PATH` (no `/opt/homebrew/bin`). Add the Homebrew folders to the search. |

## 10. Shell display, known folders and system settings

| Win32 call(s) | File(s) | macOS equivalent | Notes |
|---|---|---|---|
| `SHGetFileInfoW` (`SHGFI_SYSICONINDEX`, `SHGFI_USEFILEATTRIBUTES`), `SHGetImageList(SHIL_JUMBO)`, `DrawIconEx`, `DestroyIcon`, `CreateDIBSection`, `CreateCompatibleDC`, `SelectObject`, `GdiFlush` | `shell.c` | [`NSWorkspace.icon(forFile:)`][iconforfile], `icon(for: UTType)`; draw into a `CGBitmapContext` | Cache by content type, as `shell.c` caches by extension. |
| `SHGetFileInfoW` (`SHGFI_TYPENAME`, `SHGFI_DISPLAYNAME`) | `shell.c`, `pins.c` | [`localizedTypeDescriptionKey`][typedesc], `localizedNameKey` ([`URLResourceKey`][urlresourcekey]) | |
| `SHGetKnownFolderPath` (`FOLDERID_Desktop`, `Documents`, `Downloads`, `Music`, `Pictures`, `Videos`, `LocalAppData`, `ProgramFiles`), `SHGetFolderPathW` | `shell.c`, `db.c`, `shell_recent.c`, `play/opts.c` | [`url(for:in:appropriateFor:create:)`][urlfor]; [`applicationSupportDirectory`][appsupport]; `/Applications` | Movies is the macOS name for Videos. |
| `FOLDERID_Recent`, `IShellLinkW`, `IPersistFile` (Recent files) | `shell_recent.c` | None for all apps. [`recentDocumentURLs`][recentdocs] gives Conqueror's own list. | Spotlight can give files by `kMDItemLastUsedDate` ([`NSMetadataQuery`][mdquery]). |
| `RegGetValueW` (`AppsUseLightTheme`, `AccentColor`) | `shell.c` | [`effectiveAppearance`][appearance], [`controlAccentColor`][accent] | Bare can own this. |
| `SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION)` | `shell.c`, `play/ui.c` | [`accessibilityDisplayShouldReduceMotion`][reducemotion] | |
| `FindResourceW`, `LoadResource`, `LockResource`, `SizeofResource` | `shell.c` | Files in the bundle `Resources` folder ([bundle layout][bundle]) | |
| `GetActiveWindow`, `GetForegroundWindow`, `GetWindowThreadProcessId` | `ui_*.c`, `shell_menu.c` | `NSApp.keyWindow`, `NSApp.isActive` | Bare can give these. |
| `GetSystemInfo` (CPU count) | `ui_arc.c` | `sysconf(_SC_NPROCESSORS_ONLN)` ([`sysconf`][sysconf]) | |

## 11. Thumbnails and media data

| Win32 call(s) | File(s) | macOS equivalent | Notes |
|---|---|---|---|
| `CreateProcessW` of `ffmpeg` (`BELOW_NORMAL_PRIORITY_CLASS`), `GetExitCodeProcess`, `TerminateProcess` | `posters.c` | `posix_spawn` of a universal `ffmpeg` with a background QoS; or [`AVAssetImageGenerator`][avimagegen] | AVFoundation reads fewer video formats than ffmpeg. Keep ffmpeg for MKV and similar formats. |
| Image and document thumbnails (Windows shell thumbnail cache) | not used yet | [`QLThumbnailGenerator`][qlthumb] | Quick Look plug-ins of other apps add types. |
| `SHGetPropertyStoreFromParsingName`, `IPropertyStore_GetValue` (`PKEY_Media_Duration`), `PropVariantClear` | `media.c` | [`AVURLAsset`][avurlasset] and [`duration`][avduration] with [`load`][avload]; or Spotlight `kMDItemDurationSeconds` | A Windows property handler can hang, so `media.c` leaves a hung reader behind. Keep that design: `AVURLAsset` can also be slow on network volumes. |
| `SetThreadPriority` | `media.c`, `sizes.c` | `pthread_set_qos_class_self_np(QOS_CLASS_UTILITY)` | |
| Video frames for the Player | `play/thumbs.c` | Same code (libmpv); threads from section 16 | Only the thread calls change. |

## 12. Search: ripgrep and the goz index service

| Win32 call(s) | File(s) | macOS equivalent | Notes |
|---|---|---|---|
| `CreateProcessW` of `rg.exe` with `CreatePipe`, `SetHandleInformation`, `PROC_THREAD_ATTRIBUTE_HANDLE_LIST`, a job object, `CREATE_NO_WINDOW` | `fs.c` | `posix_spawn` of a universal `rg` with `posix_spawn_file_actions_adddup2` and `POSIX_SPAWN_CLOEXEC_DEFAULT` | Ship `rg` inside the bundle and sign it. |
| `fs_find_tool` (`%CONQUEROR_RG%`, beside the exe, `PATH`) | `fs.c` | `getenv`, `Contents/MacOS`, `PATH` | |
| `CreateFileW(\\.\pipe\goz-v1)`, `WaitNamedPipeW`, `SetNamedPipeHandleState`, `PeekNamedPipe`, overlapped `ReadFile` and `WriteFile`, `GetOverlappedResult`, `CancelIoEx` | `goz.c` | None: goz reads the NTFS MFT and USN journal | No equivalent. Use [Spotlight][mdquery] (`NSMetadataQuery`, [`MDQuery`][mdqueryref]) where it covers the scope, and the fallback walk elsewhere. |
| `OpenSCManagerW`, `OpenServiceW` (`SERVICE_QUERY_STATUS`), `CloseServiceHandle` | `goz.c` | None needed | A macOS index service would be a launchd agent ([`SMAppService`][smappservice]). |
| `GetSecurityInfo`, `CreateWellKnownSid`, `EqualSid`, `OpenProcessToken`, `GetTokenInformation` (pipe owner check) | `goz.c` | `getpeereid`, `LOCAL_PEERPID` on a Unix socket ([`getpeereid`][getpeereid]) | |
| Windows Search index | not used | Spotlight | Spotlight skips folders that the user excludes and folders with a `.noindex` name. Show "index incomplete" in those cases, as for goz. |

## 13. Players: mpv Player and the VLC helper

| Win32 call(s) | File(s) | macOS equivalent | Notes |
|---|---|---|---|
| `RegGetValueW(App Paths\mpv.exe)`, `RegGetValueW(VideoLAN\VLC InstallDir)`, `SearchPathW`, `GetBinaryTypeW` | `player.c`, `vlc_helper.c` | [`urlForApplication(withBundleIdentifier:)`][nsworkspace] (`io.mpv`, `org.videolan.vlc`); `/opt/homebrew/bin`, `/usr/local/bin` | No registry. Look in the app bundles and the Homebrew folders. |
| `CreateProcessW` (player), `AllowSetForegroundWindow` | `player.c` | `posix_spawn`; [`yieldActivation(to:)`][yield] | macOS 14 uses cooperative activation. |
| `\\.\pipe\` IPC: `CreateFileW`, `WaitNamedPipeW`, `GetNamedPipeServerProcessId`, overlapped `ReadFile`, `CancelIoEx` | `player.c` | `--input-ipc-server=` a Unix socket path in a private folder (mode 0700); `getpeereid` | Use `poll` or a [dispatch source][dispatchsource] with a wake pipe in place of overlapped I/O. |
| `EnumWindows`, `GetWindowThreadProcessId`, `PostMessageW(WM_CLOSE)`, `TerminateProcess` | `player.c` | The mpv `quit` command over IPC, then `kill(SIGTERM)`; [`NSRunningApplication.terminate`][runningapp] | |
| `winget.exe install` (`CREATE_NEW_CONSOLE`), `ShellExecuteW` of the download page | `ui_getplayer.c` | `NSWorkspace.open` of the download page; `brew install mpv` if Homebrew is present | No system package manager. |
| `LoadLibraryExW`, `GetProcAddress` (libmpv, libvlc) | `play/mpvlib.c`, `vlc_helper.c` | `dlopen`, `dlsym` ([`dlopen`][dlopen]) | Hardened runtime blocks a library that another team signed. libvlc from VLC.app needs [`disable-library-validation`][libvalidation]. |
| `RegisterClassExW`, `CreateWindowExW`, `SetWindowPos`, `SetWindowLongPtrW`, `UpdateLayeredWindow`, `SetLayeredWindowAttributes`, `DwmSetWindowAttribute`, `MonitorFromWindow`, `SetProcessDpiAwarenessContext`, message loop | `play/play.c` | [`NSWindow`][nswindow] and a child window, through Bare | libmpv draws into the `wid` view on Windows. On macOS, test `wid` with an `NSView`. If it fails, use the libmpv render API. |
| `ToUnicode`, `MapVirtualKeyW`, `GetKeyboardState`, `GetKeyState` | `play/play.c`, `vlc_helper.c` | `NSEvent.characters`, `keyCode` | Bare gives key events. |
| Full Win32 GUI: `BeginPaint`, `BitBlt`, `DrawTextW`, `CreateFontW`, `AppendMenuW`, `TrackPopupMenu`, `SetTimer`, `MessageBoxW`, `GetDpiForWindow` | `vlc_helper.c` | AppKit `NSWindow`, `NSView`, `NSMenu`, `NSTimer`, `NSAlert`; `libvlc_media_player_set_nsobject` | The helper needs a new macOS front end. |
| `CreateNamedPipeW`, `ConnectNamedPipe`, `CancelSynchronousIo` (helper is the server) | `vlc_helper.c` | `socket(AF_UNIX)`, `bind`, `listen`, `accept`; close the fd to stop a blocked call | |

## 14. Archives: 7-Zip worker and pipes

| Win32 call(s) | File(s) | macOS equivalent | Notes |
|---|---|---|---|
| `CreateProcessW` of `ConquerorArc.exe`, `CreatePipe`, `SetHandleInformation`, `InitializeProcThreadAttributeList`, `UpdateProcThreadAttribute(HANDLE_LIST)`, `CREATE_SUSPENDED`, `ResumeThread` | `arc.c` | `pipe`, `posix_spawn` with `posix_spawn_file_actions_adddup2` and `POSIX_SPAWN_CLOEXEC_DEFAULT` | `POSIX_SPAWN_CLOEXEC_DEFAULT` gives the child only the fds in the file actions. |
| `CreateJobObjectW`, `SetInformationJobObject` (`KILL_ON_JOB_CLOSE`, `DIE_ON_UNHANDLED_EXCEPTION`), `AssignProcessToJobObject`, `TerminateJobObject` | `arc.c`, `fs.c` | None exact | The worker must exit when its input pipe closes. The host can also watch the worker with `kqueue` `EVFILT_PROC`. |
| `LoadLibraryExW(7z.dll)`, `SetDefaultDllDirectories`, `GetProcAddress`, `FreeLibrary` | `arc/worker.c`, `arc/adapter.cpp` | `dlopen` of a `7z.so` built from 7-Zip source, by full path | The first plan was `7zz`. `7zz` is a program, not a library: the adapter would need a new process protocol. Build `7z.so` to keep the adapter. |
| `IInArchive`, `IOutArchive`, `IArchive*Callback`, `PropVariantInit`, `PropVariantClear`, `SysAllocString`, `SysStringByteLen` | `arc/adapter.cpp` | 7-Zip's own Unix headers (`MyWindows.h`) | These are 7-Zip interfaces, not system COM. |
| `ReadFile`, `WriteFile` frames on inherited handles | `arc/proto.h`, `arc/worker.c`, `arc.c` | `read`, `write` on the pipe fds | |
| `BCryptGenRandom` | `arc.c`, `player.c`, `arc/engine.c` | [`arc4random_buf`][arc4random], [`SecRandomCopyBytes`][secrandom] | |
| `FILE_ATTRIBUTE_REPARSE_POINT` checks, `GetDiskFreeSpaceExW` | `arc/engine.c` | `lstat`, `statfs` | |
| Alternate streams in archives (never made) | `arc/engine.c` | AppleDouble `._` files and `__MACOSX/` folders in ZIP files | Decide if extract keeps them as extended attributes, as Archive Utility does. |
| `SetErrorMode(SEM_NOGPFAULTERRORBOX)` | `arc/worker.c` | None needed | macOS writes a crash report and does not show a dialog for a helper. |

## 15. Process and pipe IPC

| Win32 call(s) | File(s) | macOS equivalent | Notes |
|---|---|---|---|
| `CreateProcessW` (new window with `--take-tab`), `CREATE_UNICODE_ENVIRONMENT` | `main.c` | A new window in the same process (`NSApp`), or `posix_spawn` of the binary | Launch Services starts one instance of an app. A second process needs `posix_spawn` of the binary, or `open -n`. |
| `CreateEventW`, `OpenEventW` (named event, tab handover) | `main.c` | A Unix socket, `kqueue` `EVFILT_USER` in one process, or a named POSIX semaphore | Named events have no equivalent. |
| `GetCurrentProcessId`, `GetProcessId`, `GetExitCodeProcess`, `WaitForSingleObject` on a process | `arc.c`, `fs.c`, `posters.c`, `ui_getplayer.c`, `rename.c`, `ui_nav.c` | `getpid`, `waitpid`, `kqueue` `EVFILT_PROC` | |
| `GetProcessTimes` (start-up time) | `main.c` | `proc_pid_rusage`, `getrusage` | |
| Overlapped I/O, `CancelIoEx`, `GetOverlappedResult` | `goz.c`, `player.c`, `sizes.c`, `vlc_helper.c` | fds with `O_NONBLOCK`, and `poll`, `kqueue` or [dispatch sources][dispatchsource] | |
| Larger services | none yet | [XPC][xpc] | Use XPC for a future index helper inside the bundle. |

## 16. Threads and sync

| Win32 call(s) | File(s) | macOS equivalent | Notes |
|---|---|---|---|
| `CreateThread`, `WaitForSingleObject` on a thread | most workers | `pthread_create`, `pthread_join`; [dispatch][dispatch] queues | |
| `SRWLOCK` (`AcquireSRWLockExclusive`, `AcquireSRWLockShared`, release calls) | most workers | `pthread_rwlock_t`; [`os_unfair_lock`][unfairlock] where all locks are exclusive | `os_unfair_lock` has no shared mode. Do not use it as a reader-writer lock. |
| `CRITICAL_SECTION` (`InitializeCriticalSection`, `EnterCriticalSection`) | `arc.c`, `shell.c`, `arc/worker.c` | `pthread_mutex_t`, [`os_unfair_lock_lock`][unfairlocklock] | |
| `CONDITION_VARIABLE` (`SleepConditionVariableSRW`, `WakeConditionVariable`, `WakeAllConditionVariable`) | `db.c`, `media.c`, `posters.c`, `sizes.c`, `play/thumbs.c` | `pthread_cond_t` with a `pthread_mutex_t` | A pthread condition needs a mutex, not a reader-writer lock. |
| `CreateEventW`, `SetEvent`, `ResetEvent`, `WaitForMultipleObjects`, `MsgWaitForMultipleObjects` | `arc.c`, `catalog.c`, `fs.c`, `goz.c`, `player.c`, `sizes.c`, `vlc_helper.c`, `arc/worker.c` | A flag with `pthread_cond_t`; `dispatch_semaphore`; `kqueue` with `EVFILT_USER` for a wait on many sources | No single call waits on events, pipes and processes together. `kqueue` comes closest. |
| `Interlocked*` (`Exchange`, `CompareExchange`, `Increment`, `Decrement`, `*Pointer`, `Increment64`) | many files | C11 `<stdatomic.h>` | Use C11 atomics in both layers. |
| `GetTickCount`, `GetTickCount64`, `QueryPerformanceCounter`, `QueryPerformanceFrequency` | many files | `clock_gettime_nsec_np(CLOCK_UPTIME_RAW)`, `mach_absolute_time` | |
| `CoInitializeEx`, `CoUninitialize`, `OleInitialize`, `OleUninitialize` | `main.c`, `ops.c`, `media.c`, `shell.c`, `clipboard_files.c` | None needed | AppKit calls belong on the main thread instead. |

## 17. Installer (`cmake/NSIS.template.in`)

| Windows action | File(s) | macOS equivalent | Notes |
|---|---|---|---|
| Per-user install to `$LOCALAPPDATA\Programs`, `RequestExecutionLevel user` | `NSIS.template.in` | A universal `.app` bundle in a DMG; the user drags it to `/Applications` ([packaging][packaging], [universal binary][universal]) | |
| Uninstaller, `HKCU ...\Uninstall` keys | `NSIS.template.in` | None | The user moves the app to the Trash. Saved state stays in Application Support. |
| Start menu and desktop shortcuts | `NSIS.template.in` | None needed | Launchpad and Spotlight find apps in `/Applications`. |
| Archive file association: ProgID, `OpenWithProgids`, `Applications\Conqueror.exe\SupportedTypes`, `SHChangeNotify(SHCNE_ASSOCCHANGED)` | `NSIS.template.in` | [`CFBundleDocumentTypes`][doctypes] with role Viewer; [`UTImportedTypeDeclarations`][importedtypes]; [`setDefaultApplication`][setdefault] only after the user asks | Launch Services reads `Info.plist` when the app is first seen. No change notification is needed. |
| Optional goz service (`gozd.exe install` with `runas`), `OpenSCManagerW` check | `NSIS.template.in` | None in this milestone | A future index helper would use [`SMAppService`][smappservice]. |
| Optional Player section (`ConquerorPlayer.exe`, `libmpv-2.dll`) | `NSIS.template.in` | A helper app in `Contents/Helpers` or `Contents/MacOS` ([bundle layout][bundle]) | Sign each helper and each dylib. |
| Close Conqueror if it is open before an update | `NSIS.template.in` | None needed | The user replaces the bundle. Sparkle or a similar updater can do it later. |
| `signtool sign /fd sha256 /tr` | `cmake/sign_staged.cmake` | `codesign` with a Developer ID certificate, [hardened runtime][hardened], then [notarization][notarize] and `stapler` | See "Notarization". |

## Privacy rules (TCC)

macOS asks the user before an app reads protected locations. The system calls this Transparency, Consent and
Control (TCC). The [Apple Platform Security guide][tccsecurity] lists the protected locations. They include Desktop,
Documents, Downloads, iCloud Drive, removable volumes and network volumes. A file manager touches all of them.

1. Add a purpose string for each protected location to `Info.plist`: [`NSDesktopFolderUsageDescription`][desktopkey],
   [`NSDocumentsFolderUsageDescription`][documentskey], [`NSDownloadsFolderUsageDescription`][downloadskey],
   [`NSRemovableVolumesUsageDescription`][removablekey] and [`NSNetworkVolumesUsageDescription`][networkkey].
2. Expect the Files and Folders prompt on the first read of each location, not at start-up. Do not read Desktop,
   Documents or Downloads in the background at start-up, because this shows the prompts before the user acts.
3. Treat `EPERM` from a protected location as "access denied by privacy settings". Show a message with a button that
   opens System Settings > Privacy & Security > Files and Folders ([Mac User Guide][tccuser]).
4. Ask for Full Disk Access only for whole-disk search and folder sizes. The user must add the app by hand. Apple
   tells users to prefer specific folders to Full Disk Access ([support article][fda]).
5. Do not count on the settings list: a folder that the user selects in `NSOpenPanel` or drops on the app is
   readable, and the list does not always show this.

Some locations stay closed even with Full Disk Access, for example parts of `/System` under System Integrity
Protection ([SIP][sip]). The enumeration code must skip such folders and continue.

## Sandbox and security-scoped bookmarks

The [App Sandbox][sandbox] limits an app to its container and to files that the user selects
([user-selected entitlement][userselected], [sandbox entitlement][sandboxentitlement]). A Mac App Store app must
use the sandbox. A Developer ID app can choose.

- Ship the first macOS release outside the sandbox, with Developer ID. A file manager that runs ripgrep, mpv, VLC
  and a 7-Zip worker on any folder does not fit the sandbox well.
- If a sandboxed build comes later, keep each folder that the user opens as a security-scoped bookmark
  ([`bookmarkData(options:)`][bookmark] with `.withSecurityScope`). Call
  [`startAccessingSecurityScopedResource`][startaccess] before use and the stop call after
  ([Accessing files from the macOS App Sandbox][sandboxfiles]).
- Pins, tabs, history and search roots then need a bookmark next to each path in the database. The path alone does
  not give access after a restart.
- Helpers that the sandboxed app starts inherit its sandbox. They cannot read a folder that the app cannot read.

## Notarization

Gatekeeper blocks a downloaded app that Apple has not notarized.

1. Sign every Mach-O file in the bundle with a Developer ID Application certificate: the app, `ConquerorArc`,
   `ConquerorPlayer`, `ConquerorVLC`, `rg`, `ffmpeg`, `7z.so` and `libmpv`.
2. Turn on the [hardened runtime][hardened] for each executable. Add only the entitlements that a helper needs
   ([entitlements][entitlements]), for example [`disable-library-validation`][libvalidation] for the VLC helper.
3. Send the DMG to the notary service with `notarytool` ([Notarizing macOS software][notarize]).
4. Staple the ticket to the DMG with `stapler`.
5. Fix the problems that the notary log names ([common issues][notaryissues]).

## Features with no macOS equivalent

- Explorer shell context menu handlers of other apps (`IContextMenu`). Use `NSMenu`, Services and Share.
- The Properties dialog (`SHObjectProperties`). Finder "Get Info" opens only through Apple Events.
- The Explorer undo list (`FOFX_ADDUNDORECORD`) and the shell elevation prompt in `IFileOperation`.
- Cut and Paste of files between apps (`Preferred DropEffect`). Finder only copies, and moves with Option-Command-V.
- Alternate data streams. Extended attributes and resource forks are the nearest feature.
- Short 8.3 names, drive letters, junctions and NTFS mount folders.
- The system-wide Recent folder of `.lnk` files.
- goz (NTFS MFT and USN journal). Spotlight and the fallback walk replace it, with different coverage.
- Job objects with `KILL_ON_JOB_CLOSE`. Helpers must exit when their pipe closes.
- Named kernel events (`OpenEventW`).
- The App Paths registry, `winget`, and the Windows uninstall list.

## Calls not mapped

All calls in this inventory have a macOS equivalent or a "no equivalent" entry. Two entries need a test on a Mac
before the design is final: Finder Put Back for items that `trashItem` moved, and the libmpv `wid` option with an
`NSView`.

## References

The link targets follow. Rendered Markdown hides this list and shows each target as a link in the text above.
Most links go to developer.apple.com. The TCC guides and the Full Disk Access article go to support.apple.com.
The man pages for `getattrlistbulk`, `clonefile`, `rename` and `chflags` go to Apple's xnu source on GitHub,
because developer.apple.com has no page for them.

[accent]: https://developer.apple.com/documentation/appkit/nscolor/controlaccentcolor
[apfs]: https://developer.apple.com/documentation/foundation/about-apple-file-system
[appearance]: https://developer.apple.com/documentation/appkit/nsapplication/effectiveappearance
[appleevents]: https://developer.apple.com/documentation/bundleresources/information-property-list/nsappleeventsusagedescription
[appsupport]: https://developer.apple.com/documentation/foundation/filemanager/searchpathdirectory/applicationsupportdirectory
[arc4random]: https://developer.apple.com/library/archive/documentation/System/Conceptual/ManPages_iPhoneOS/man3/arc4random.3.html
[avduration]: https://developer.apple.com/documentation/avfoundation/avasset/duration
[avimagegen]: https://developer.apple.com/documentation/avfoundation/avassetimagegenerator
[avload]: https://developer.apple.com/documentation/avfoundation/avasynchronouskeyvalueloading/load(_:isolation:)
[avurlasset]: https://developer.apple.com/documentation/avfoundation/avurlasset
[begindrag]: https://developer.apple.com/documentation/appkit/nsview/begindraggingsession(with:event:source:)
[bitmaprep]: https://developer.apple.com/documentation/appkit/nsbitmapimagerep
[bookmark]: https://developer.apple.com/documentation/foundation/url/bookmarkdata(options:includingresourcevaluesforkeys:relativeto:)
[bulkthread]: https://developer.apple.com/forums/thread/766035
[bundle]: https://developer.apple.com/documentation/bundleresources/placing-content-in-a-bundle
[capacity]: https://developer.apple.com/documentation/foundation/urlresourcekey/volumeavailablecapacityforimportantusagekey
[casekey]: https://developer.apple.com/documentation/foundation/urlresourcekey/volumesupportscasesensitivenameskey
[cfdateformatter]: https://developer.apple.com/documentation/corefoundation/cfdateformatter
[cfstringcompare]: https://developer.apple.com/documentation/corefoundation/cfstringcompare(_:_:_:)
[cgimagedest]: https://developer.apple.com/documentation/imageio/cgimagedestination
[chflags]: https://github.com/apple-oss-distributions/xnu/blob/main/bsd/man/man2/chflags.2
[clonefile]: https://github.com/apple-oss-distributions/xnu/blob/main/bsd/man/man2/clonefile.2
[copyfile]: https://developer.apple.com/library/archive/documentation/System/Conceptual/ManPages_iPhoneOS/man3/copyfile.3.html
[copyitem]: https://developer.apple.com/documentation/foundation/filemanager/copyitem(at:to:)
[desktopkey]: https://developer.apple.com/documentation/bundleresources/information-property-list/nsdesktopfolderusagedescription
[didmount]: https://developer.apple.com/documentation/appkit/nsworkspace/didmountnotification
[dispatch]: https://developer.apple.com/documentation/dispatch
[dispatchsource]: https://developer.apple.com/documentation/dispatch/dispatchsource
[dlopen]: https://developer.apple.com/library/archive/documentation/System/Conceptual/ManPages_iPhoneOS/man3/dlopen.3.html
[doctypes]: https://developer.apple.com/documentation/bundleresources/information-property-list/cfbundledocumenttypes
[documentskey]: https://developer.apple.com/documentation/bundleresources/information-property-list/nsdocumentsfolderusagedescription
[downloadskey]: https://developer.apple.com/documentation/bundleresources/information-property-list/nsdownloadsfolderusagedescription
[dragdest]: https://developer.apple.com/documentation/appkit/nsdraggingdestination
[dragsession]: https://developer.apple.com/documentation/appkit/nsdraggingsession
[dragsource]: https://developer.apple.com/documentation/appkit/nsdraggingsource
[entitlements]: https://developer.apple.com/documentation/bundleresources/entitlements
[fcntl]: https://developer.apple.com/library/archive/documentation/System/Conceptual/ManPages_iPhoneOS/man2/fcntl.2.html
[fda]: https://support.apple.com/149699
[fileid]: https://developer.apple.com/documentation/foundation/urlresourcekey/fileresourceidentifierkey
[fileprovider]: https://developer.apple.com/documentation/fileprovider
[fileurltype]: https://developer.apple.com/documentation/appkit/nspasteboard/pasteboardtype/fileurl
[findersync]: https://developer.apple.com/documentation/findersync
[fsevents]: https://developer.apple.com/documentation/coreservices/file_system_events
[fseventsguide]: https://developer.apple.com/library/archive/documentation/Darwin/Conceptual/FSEvents_ProgGuide/Introduction/Introduction.html
[fsync]: https://developer.apple.com/library/archive/documentation/System/Conceptual/ManPages_iPhoneOS/man2/fsync.2.html
[fts]: https://developer.apple.com/library/archive/documentation/System/Conceptual/ManPages_iPhoneOS/man3/fts.3.html
[getattrlist]: https://developer.apple.com/library/archive/documentation/System/Conceptual/ManPages_iPhoneOS/man2/getattrlist.2.html
[getattrlistbulk]: https://github.com/apple-oss-distributions/xnu/blob/main/bsd/man/man2/getattrlistbulk.2
[getfsstat]: https://developer.apple.com/library/archive/documentation/System/Conceptual/ManPages_iPhoneOS/man2/getfsstat.2.html
[getpeereid]: https://developer.apple.com/library/archive/documentation/System/Conceptual/ManPages_iPhoneOS/man3/getpeereid.3.html
[getxattr]: https://developer.apple.com/library/archive/documentation/System/Conceptual/ManPages_iPhoneOS/man2/getxattr.2.html
[hardened]: https://developer.apple.com/documentation/security/hardened-runtime
[iconforfile]: https://developer.apple.com/documentation/appkit/nsworkspace/icon(forfile:)
[importedtypes]: https://developer.apple.com/documentation/bundleresources/information-property-list/utimportedtypedeclarations
[kqueue]: https://developer.apple.com/library/archive/documentation/System/Conceptual/ManPages_iPhoneOS/man2/kqueue.2.html
[launchservices]: https://developer.apple.com/documentation/coreservices/launch_services
[libvalidation]: https://developer.apple.com/documentation/bundleresources/entitlements/com.apple.security.cs.disable-library-validation
[mdquery]: https://developer.apple.com/documentation/foundation/nsmetadataquery
[mdqueryref]: https://developer.apple.com/documentation/coreservices/mdquery
[mkdirp]: https://developer.apple.com/documentation/foundation/filemanager/createdirectory(at:withintermediatedirectories:attributes:)
[mountedvolumes]: https://developer.apple.com/documentation/foundation/filemanager/mountedvolumeurls(includingresourcevaluesforkeys:options:)
[networkkey]: https://developer.apple.com/documentation/bundleresources/information-property-list/nsnetworkvolumesusagedescription
[notarize]: https://developer.apple.com/documentation/security/notarizing-macos-software-before-distribution
[notaryissues]: https://developer.apple.com/documentation/security/resolving-common-notarization-issues
[nsmenu]: https://developer.apple.com/documentation/appkit/nsmenu
[nspasteboard]: https://developer.apple.com/documentation/appkit/nspasteboard
[nsuuid]: https://developer.apple.com/documentation/foundation/nsuuid
[nswindow]: https://developer.apple.com/documentation/appkit/nswindow
[nsworkspace]: https://developer.apple.com/documentation/appkit/nsworkspace
[open]: https://developer.apple.com/library/archive/documentation/System/Conceptual/ManPages_iPhoneOS/man2/open.2.html
[openpanel]: https://developer.apple.com/documentation/appkit/nsopenpanel
[openwith]: https://developer.apple.com/documentation/appkit/nsworkspace/open(_:withapplicationat:configuration:completionhandler:)
[packaging]: https://developer.apple.com/documentation/xcode/packaging-mac-software-for-distribution
[posixspawn]: https://developer.apple.com/library/archive/documentation/System/Conceptual/ManPages_iPhoneOS/man2/posix_spawn.2.html
[promiseprovider]: https://developer.apple.com/documentation/appkit/nsfilepromiseprovider
[promisereceiver]: https://developer.apple.com/documentation/appkit/nsfilepromisereceiver
[qlthumb]: https://developer.apple.com/documentation/quicklookthumbnailing/qlthumbnailgenerator
[recentdocs]: https://developer.apple.com/documentation/appkit/nsdocumentcontroller/recentdocumenturls
[recycle]: https://developer.apple.com/documentation/appkit/nsworkspace/recycle(_:completionhandler:)
[reducemotion]: https://developer.apple.com/documentation/appkit/nsworkspace/accessibilitydisplayshouldreducemotion
[removablekey]: https://developer.apple.com/documentation/bundleresources/information-property-list/nsremovablevolumesusagedescription
[removefile]: https://developer.apple.com/library/archive/documentation/System/Conceptual/ManPages_iPhoneOS/man3/removefile.3.html
[rename]: https://github.com/apple-oss-distributions/xnu/blob/main/bsd/man/man2/rename.2
[reveal]: https://developer.apple.com/documentation/appkit/nsworkspace/activatefileviewerselecting(_:)
[runningapp]: https://developer.apple.com/documentation/appkit/nsrunningapplication
[sandbox]: https://developer.apple.com/documentation/security/app-sandbox
[sandboxentitlement]: https://developer.apple.com/documentation/bundleresources/entitlements/com.apple.security.app-sandbox
[sandboxfiles]: https://developer.apple.com/documentation/security/accessing-files-from-the-macos-app-sandbox
[secrandom]: https://developer.apple.com/documentation/security/secrandomcopybytes(_:_:_:)
[selectfile]: https://developer.apple.com/documentation/appkit/nsworkspace/selectfile(_:infileviewerrootedatpath:)
[services]: https://developer.apple.com/documentation/appkit/nsapplication/servicesprovider
[setdefault]: https://developer.apple.com/documentation/appkit/nsworkspace/setdefaultapplication(at:toopen:completion:)
[sharing]: https://developer.apple.com/documentation/appkit/nssharingservicepicker
[sip]: https://developer.apple.com/documentation/security/disabling-and-enabling-system-integrity-protection
[smappservice]: https://developer.apple.com/documentation/servicemanagement/smappservice
[startaccess]: https://developer.apple.com/documentation/foundation/nsurl/startaccessingsecurityscopedresource()
[statfs]: https://developer.apple.com/library/archive/documentation/System/Conceptual/ManPages_iPhoneOS/man2/statfs.2.html
[stdcompare]: https://developer.apple.com/documentation/foundation/nsstring/localizedstandardcompare(_:)
[sysconf]: https://developer.apple.com/library/archive/documentation/System/Conceptual/ManPages_iPhoneOS/man3/sysconf.3.html
[tccsecurity]: https://support.apple.com/guide/security/secddd1d86a6/web
[tccuser]: https://support.apple.com/guide/mac-help/mchld5a35146/mac
[trashitem]: https://developer.apple.com/documentation/foundation/filemanager/trashitem(at:resultingitemurl:)
[typedesc]: https://developer.apple.com/documentation/foundation/urlresourcekey/localizedtypedescriptionkey
[ubiq]: https://developer.apple.com/documentation/foundation/urlresourcekey/ubiquitousitemdownloadingstatuskey
[universal]: https://developer.apple.com/documentation/apple-silicon/building-a-universal-macos-binary
[unfairlock]: https://developer.apple.com/documentation/os/os_unfair_lock
[unfairlocklock]: https://developer.apple.com/documentation/os/os_unfair_lock_lock
[unlink]: https://developer.apple.com/library/archive/documentation/System/Conceptual/ManPages_iPhoneOS/man2/unlink.2.html
[urlfor]: https://developer.apple.com/documentation/foundation/filemanager/url(for:in:appropriatefor:create:)
[urlforapp]: https://developer.apple.com/documentation/appkit/nsworkspace/urlforapplication(toopen:)-7qkzf
[urlresourcekey]: https://developer.apple.com/documentation/foundation/urlresourcekey
[urlsforapps]: https://developer.apple.com/documentation/appkit/nsworkspace/urlsforapplications(toopen:)-ualk
[userselected]: https://developer.apple.com/documentation/bundleresources/entitlements/com.apple.security.files.user-selected.read-write
[volumeid]: https://developer.apple.com/documentation/foundation/urlresourcekey/volumeidentifierkey
[volumelocal]: https://developer.apple.com/documentation/foundation/urlresourcekey/volumeislocalkey
[xpc]: https://developer.apple.com/documentation/xpc
[yield]: https://developer.apple.com/documentation/appkit/nsapplication/yieldactivation(to:)
