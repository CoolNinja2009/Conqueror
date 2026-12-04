# BareSplorer product specification

BareSplorer is a standalone Windows 11 file manager for people who work across large drives, project folders and video libraries. A user can find a file while typing, open its containing folder in a second pane, move a selection with the keyboard, and resume a video from its thumbnail. The same workflows work in two appearances, Liquid and Normal. Windows continues to provide file associations, shell actions and permission prompts.

## The main window

Follow the supplied Explorer reference for the navigation hierarchy. Across the top are tabs, then Back, Forward, Up and Refresh, the editable breadcrumb bar ending at the current folder, and a separate search field. Below sits the command bar with New, Cut, Copy, Paste, Rename, Share where supported, Delete, Sort, View and an overflow menu. The left pane contains Home, pinned folders, known folders, This PC, drives and network locations. The center holds the active folder. A details or preview pane opens on the right. A status line reports item count, selection size when known, search scope and active transfers.

Each tab owns its location, navigation history, filter, selection, sort order and scroll position. Back restores the previous view with the original item visible. Split view gives each pane its own location and history. Commands act on the focused pane and show the destination before a transfer across panes. Support reopening a closed tab, moving tabs between windows, restoring the previous session by preference, and starting with a folder path from the command line.

Details, list and thumbnail views share selection by file identity. Details supports column resizing, sorting, type, modified time, size and optional media duration. A directory change updates affected rows without resetting focus. Opening a huge or slow folder displays entries in batches. Unavailable drives, empty folders, denied access and partial search results each have a distinct state and recovery action.

## Address bar and command prompt

A breadcrumb click opens that ancestor. Clicking empty space in the bar, pressing Alt+D or Ctrl+L selects the editable path. Escape restores the breadcrumbs. Enter commits exactly once. The search field retains its own query and Ctrl+F shortcut.

| Input in the address bar | Result on Enter |
| --- | --- |
| Existing absolute, relative, quoted, environment-variable or UNC path | Expand path variables for navigation, resolve relative to the active pane, then navigate to the folder or open the file through its Windows association. Existing paths take priority over command names. |
| Bare command name such as `cmd` or `cmd.exe` | Open an interactive system Command Prompt in the active filesystem folder. Resolve this built-in shortcut to the system executable. |
| `cmd /k dir /a` or `cmd /c dir` | Pass the explicitly entered command tail to the system command processor. Honor keep-open or exit semantics. Preserve quoting and shell operators in the command tail. |
| `>dir /a` or `>git status` | Show a command indicator while editing. Enter opens an interactive CMD window and executes the text following the prefix. |
| Recognized executable plus arguments, such as `notepad notes.txt` | Launch the resolved executable directly with the supplied arguments and active folder as working directory. Show the resolved program in the suggestion. |
| Unresolved ordinary text | Keep the text editable and offer Search this location or Run in Command Prompt. A misspelled path must never accidentally execute. |

Typing, selecting a suggestion with arrows, pasting and restoring history never execute a command. A multiline paste into command mode requires review before execution. Run as the signed-in user. Pass the working directory separately from command text. For UNC folders, use a tested CMD launcher that establishes the share with pushd and reports mapping failures. Home, search results and other virtual locations have no implicit working directory. Offer the focused result’s containing folder or ask the user to select a folder. Keep command history optional and clearable.

## Search

Ctrl+F searches the current folder and descendants. Ctrl+Shift+F opens a global search across configured locations. Show the scope in the field and keep it visible in results. Filename and path queries start on typing. Support quoted phrases, extension, date and size filters, exclusions, wildcard and explicit regex, with examples available in the search menu. A separate content option searches readable text inside files and shows matching snippets. Report inaccessible and unsupported content as skipped. Enter opens the selected result. Open containing folder restores selection there.

Use goz as the initial open source search backend. Its service builds an index from NTFS metadata and follows the change journal, so filename queries can use an existing index. It provides a named pipe for applications, query filters and volume status. Keep a persistent asynchronous client in BareSplorer. Cap the first page at 100 rows, request additional pages as needed and discard replies for superseded queries. Rank exact names and prefixes first by default, with deterministic ties. Apply explicit user sorting across all matches before paging. Verify provider support for paging, ranking and cancellation against the pinned release and implement missing behavior in the adapter. [goz](https://github.com/mustafaahci/goz) · [Everything indexing model](https://www.voidtools.com/support/everything/indexes/)

The UI always runs as the current user. Make whole-volume indexing opt-in during setup. Upstream goz uses an elevated service and exposes indexed names and metadata to local clients across ordinary filesystem permission boundaries. A shared-PC installation defaults to indexing user-selected, readable roots under the user account. Shipping whole-volume mode for multiple users requires enforcing caller visibility before returning names, paths, counts or suggestions. Disclose indexing scope and provide pause, rebuild and remove-index controls. [goz security model](https://github.com/mustafaahci/goz#security)

For exFAT USB disks, network shares, disabled services and installations without admin access, enumerate selected roots in the background under the user token, store a per-user filename index, and reconcile changes on reconnect. Track volume identity independently of drive letter. Mark disconnected results offline and never reuse them for a different disk. Recover missed journal history with a rebuild and mark results incomplete until ready. Offer text content search on demand with ripgrep, honoring the chosen scope, exclusions and hidden-file preferences. Cloud placeholders require user consent before a search downloads content. [ripgrep](https://github.com/BurntSushi/ripgrep)

## Video thumbnails and playback

Every video tile has a cached poster and duration when available. A thin bar along its bottom shows **watched position divided by duration**. A 90-minute video stopped at minute 24 displays a 27% fill and the accessible label “24 of 90 minutes.” The grid can be sorted by last watched or filtered to Continue watching. Hover or keyboard focus reveals Play, Resume and Start over. Hover preview, if enabled, is silent and never advances watch history.

Offer two tracked playback choices. Launch mpv as a managed child with a private Windows IPC endpoint, observe the loaded path, playback time, duration, pause and end events, and seek after the correct file loads. For VLC, ship a playback helper built against a pinned stable LibVLC major version, with its matching runtime and plugin directory. Give it its own player window, audio and subtitle selectors, fullscreen and keyboard controls. Subscribe to media changes, time changes and playback termination. Both adapters emit the same media identity, position, duration, session ID and end reason. Independent launches through Open with keep the last known position unless the external player supplies an explicit integration. [mpv JSON IPC and properties](https://mpv.io/manual/stable/) · [LibVLC player API](https://videolan.videolan.me/libvlc/group__libvlc__media__player.html)

Persist position every five seconds while playing and immediately on pause, committed seek, media change and clean close. Track session order so an old player closing cannot overwrite a newer session. Returning to an earlier point intentionally updates the bar. Mark watched on natural completion, allow Mark watched and Clear progress, and start a completed video at the beginning unless the user selects a position. Unknown duration shows elapsed time only. Private playback writes no history. A crashed player retains its latest checkpoint.

Use volume identity and file ID to follow local renames. Use a normalized path and size/modification fingerprint where IDs are unavailable. Detect replacements before attaching old progress. Keep playback records independent of the disposable poster cache. Prefer Windows thumbnail providers for visible items and a background FFmpeg decoder for missing posters. Bound simultaneous decodes and cache size, cancel scrolled-away requests and never start a player per tile.

## File management

Provide mouse and keyboard selection, range and disjoint selections, type-to-select, inline F2 rename, bulk rename with a before/after preview, drag and drop within and across windows, file clipboard interoperability, and shell context menus including Open with and Properties. Support ordinary paths, Unicode, long paths, UNC paths, shortcuts and reparse points. Navigation through a link is an explicit user action. Recursive operations detect cycles. Recycle Bin, known folders and virtual items retain their shell identities for actions that cannot use a filesystem path.

Use Windows Shell operations for copy, move, rename, recycle, delete and new folder. A transfer panel shows per-job source, destination, bytes or item counts, conflicts, cancellation and final outcome. Offer replace, skip and keep both with previewable scope. Cross-volume moves preserve the source until the copy succeeds. Show which items completed after partial failure. Offer undo only for operations with a valid inverse and recheck identity before reversing. Permanent deletion explicitly identifies the affected items. Use Windows permission prompts for individual operations. [IFileOperation](https://learn.microsoft.com/en-us/windows/win32/api/shobjidl_core/nn-shobjidl_core-ifileoperation)

Power features include pinned searches, a keyboard command palette, bulk rename, side-by-side folder comparison by name/size/date, and the bundled archive manager below. Preview images, supported video, plain text and basic file metadata without opening their associated applications.

## Clipboard across Windows applications

Ctrl+C, Ctrl+X and Ctrl+V follow keyboard focus. In a file pane they operate on the selection or destination folder. In the address bar, search field and rename editor they operate on text. Copy paths explicitly publishes Unicode text, one full path per line, suitable for an editor or terminal. A copied screenshot can be pasted into a folder as a new PNG with an editable name. Pasting plain text into a folder offers Paste as text file. Pasting text into the address bar follows the command confirmation rules above.

Use the system OLE clipboard in both directions. Offer existing filesystem selections as a Unicode CF_HDROP file list, and include shell item identifiers when available. Accept shell file lists and virtual files supplied through FILEGROUPDESCRIPTORW and indexed FILECONTENTS streams, including multiple attachments without local paths. Copying archive entries supplies virtual files with delayed extraction. Offer an explicit “Extract and copy files” fallback for apps that require ordinary local paths. Retain staged files long enough for a receiving app to finish reading. Use the same transfer implementation for clipboard and drag/drop where their semantics match. The receiving app chooses the representation it supports. [Windows Shell clipboard formats](https://learn.microsoft.com/en-us/windows/win32/shell/clipboard)

Publish preferred copy or move intent and honor the receiver’s performed-effect and paste-success notifications. Cut marks pending items and preserves the originals until a successful move. A receiver that copies, cancels or fails must leave the source intact. Prevent double deletion when the receiver already performed the move. Copying a new selection clears obsolete cut highlighting. Ordinary copied file lists must remain pasteable after the source window closes. Retain a bounded clipboard owner for outstanding virtual streams until ownership changes or materialization finishes. Recheck names, access and conflicts at paste time.

Release tests exercise Explorer ↔ BareSplorer copy and cut, BareSplorer ↔ a second instance, bulk Unicode paths on a network share, folder trees, copy into a file-accepting mail composer, incoming virtual attachments, screenshot paste and Copy paths into a text editor. Repeat with the source window closed, the destination read-only, a collision canceled and clipboard ownership replaced during preparation. Check resulting bytes, source retention and cleanup.

## Bundled archive manager

Ship an archive manager powered by a pinned 7-Zip engine inside the BareSplorer installer. Open an archive as a tab or a dedicated BareSplorer window. The browser, creation sheet, password prompt, conflict dialogs and job history use the same Bare controls, shortcuts, focus rules and active Liquid or Normal appearance as the file manager. A clean machine must support the entire workflow after a single installation. Archive associations are opt-in.

| Action | Behavior |
| --- | --- |
| Compress selection | Offer Quick ZIP for sharing, Quick 7z for dense storage, and Compress… for custom settings. Show destination, output name, format, estimated memory and source count before starting. |
| Tune compression | Expose Store, Fast, Normal and Ultra presets, plus method, dictionary, thread limit, solid mode, split-volume size and encryption where supported. Offer AES-256 for 7z and ZIP, and filename encryption for 7z. Label encrypted ZIP compatibility and save presets without passwords. |
| Browse and modify | List, filter, preview, test integrity, extract selected entries or extract all. For writable formats support adding files by paste or drop, renaming and deleting entries. Publish a tested capability table. Include ZIP and 7z creation and updates, tar.gz creation and extraction, and RAR extraction. Explain unavailable actions in the UI. |
| Run jobs | Share the transfer panel with file operations. Show input bytes, output bytes, ratio, elapsed time and cancellation. Distinguish compression, verification and final commit. Allow opening the destination or copying the completed archive. |

Host the engine in a dedicated worker with a small native C++ adapter for callbacks, streaming and password prompts. Deliver passwords through private process communication and keep them out of command lines, logs and presets. Write new or updated archives to a sibling temporary output, verify before replacing an existing archive, and preserve the original on cancellation, worker failure or insufficient space. Stage multipart outputs together and track cleanup or recovery if publication is interrupted.

Before extraction validate destinations, absolute paths, parent traversal, links, device names and collisions. Enforce destination containment during writes as well as during preflight. Bound extraction by actual expanded bytes and available space. Prompt on conflicts and report partial results. Release tests round-trip a mixed Unicode directory tree, verify file hashes, interoperate with stock 7-Zip and Windows ZIP support for ordinary ZIPs, and cover wrong passwords, truncated archives, missing parts, unsafe paths, disk-full and cancel-during-update cases. Exercise these flows in both appearances. [7-Zip formats and encryption](https://www.7-zip.org/)

## Folder sizes at a glance

Show a folder’s recursive logical size in the same Size column as files, and beside or below its name in list and tile views. For example, Projects can show **12.4 GB** while an adjacent folder shows **860 MB**. Use adaptive decimal units by default, with preferences for fixed GB or binary units. The tooltip gives exact bytes, item count, calculation time and coverage. Sort by underlying bytes. Keep the selected row anchored as results arrive.

Use cached totals immediately. Populate missing totals for visible local folders on a bounded background queue and invalidate ancestor totals on changes, including both parents of a move. Key cached totals by volume, folder identity and user scope. Offer Calculate now, Recalculate and a setting to disable automatic scans. Network, removable and cloud locations default to on-demand calculation. Query metadata without downloading placeholders. Skip junction targets and directory symlinks. For logical totals count each named file entry, including hard links, and explain that the figure measures the listed contents. Deduplicate overlapping selected roots in the selection total.

Distinguish zero bytes, calculating, cached, partial and unavailable. If access is denied halfway through, show “At least 4.2 GB” and the skipped count. Only a completely counted empty folder displays zero. Acceptance covers an empty folder, a junction cycle, hard links, denied children, a rename across parents and unplugging a drive during calculation. Opening a folder with cold totals must still meet the first-row browsing target.

## Context actions for the current selection

| Action | Product behavior |
| --- | --- |
| Open with Code | Show on the background of a filesystem directory and on selected folders or files. Background opens the active folder. One selected folder opens as a project. Multiple folders open together in one multi-root workspace, with selected files opened as editors. Pass paths as distinct arguments to the configured VS Code installation. Resolve the target before invocation and handle spaces, Unicode and command characters literally. If Code is unavailable, offer Locate Code in integration settings. |
| Add to New Folder… | Offer directly on the first menu for one or more selected files or folders. Prompt inline for the new name, show the parent and item count, then create the folder and move the selection into it. Escape before confirmation leaves the filesystem untouched. Select the resulting folder and expose one Undo action. |
| Move to Folder… and Copy to Folder… | Choose an existing destination using recent locations, pinned folders, the other pane or a browsable picker. Show the operation, destination and selection count before committing. For search results from multiple parents, require an explicit destination parent for Add to New Folder and retain each original parent for undo. |
| Installed tools | Offer applicable commands such as PowerRename, Image Resizer, File Locksmith, Open in Terminal and WizTree through shell handlers or configured application integrations. Let users pin, reorder or hide commands separately for folder backgrounds, files, folders and mixed selections. Include Copy paths for all selected items, one path per line. |

Use the selection captured when the menu opens. Revalidate identities before acting and report missing items. Refuse to group a folder inside itself. If the proposed new folder already exists, keep the name field open for correction. A failed or interrupted group operation identifies every successful and failed move. Undo reverses successful moves to their original parents with conflict handling and removes the newly created folder only if it is still the same folder and empty. Never silently remove files added to it later.

Release checks cover one file, one directory, a mixed selection, multiple parents, a disconnected destination, an existing name and partial failure. Verify keyboard invocation through Shift+F10, usable text labels for icon actions, identical behavior in Normal and Liquid, and a single Code invocation for a bulk selection.

## Usability requirements from public reports

| Reported friction | BareSplorer requirement and acceptance check |
| --- | --- |
| Users repeatedly disable date grouping or rebuild columns after reopening Downloads. [Microsoft Q&A discussion](https://learn.microsoft.com/en-us/answers/questions/3840386/completely-disable-file-grouping-always-everywhere?page=28) · [User reports about folder columns](https://www.reddit.com/r/Windows11/comments/1u7yvif/thirty_years_later_file_explorer_still_forgets/) | Offer “This folder”, “This folder and subfolders” and “All folders” when saving a view. An explicit folder override wins over inherited settings. Persist Group by None, columns, widths, density and sort order. Open Downloads through Home, a drive path and a restored tab after restart and verify the same view. |
| Frequently used tools are buried in a second context menu, and users report delays opening the first one. [Windows 11 context menu discussion](https://www.reddit.com/r/Windows11/comments/1vr5hbd/improving_file_explorer_context_menu_faster/) | Pinned actions appear on the first menu. Draw built-in actions immediately. Resolve slow optional providers outside the interaction path, reserve their positions while loading and keep keyboard focus stable. Inject a delayed provider and verify Copy and Rename remain usable. |
| Organizing a selection requires creating a folder and manually transferring the same items. [PowerToys feature request](https://github.com/microsoft/PowerToys/issues/3569) · [Independent duplicate request](https://github.com/microsoft/PowerToys/issues/28226) | Make Add to New Folder a built-in selection action with a configurable shortcut. From a keyboard selection, complete grouping with the shortcut, folder name and Enter. Undo restores the original locations. |

## Liquid and Normal appearance

Liquid uses Bare’s backdrop refraction on navigation, active tab, selection controls and floating panels. Keep filenames crisp over a stable surface. Tab changes slide the active indicator, sidebar and preview panes spring from their current width, button presses compress and release, and menus emerge from their invoking control. Apply a common motion system across all interactions. Suggested starting durations are 90–140 ms for feedback and 160–240 ms for panels. Retarget animations from their current position when input reverses. Keyboard focus and hit targets respond immediately. Recycled rows never inherit another file’s animation.

Normal reproduces the Windows 11 Explorer layout shown in the reference, using system colors, Segoe UI, compact command bar, familiar breadcrumb spacing, standard selection highlights and conventional menus. Match light and dark reference captures at 100%, 150% and 200% scaling. Both appearances share commands, sorting, shortcuts and persisted state. Switching appearance during playback or a copy preserves the operation. Follow system reduced-motion and high-contrast preferences in both modes. Offer opaque surfaces and a manual motion setting. Animate only while the scene changes.

## Implementation and dependencies

Use C11 for the application and Bare UI, with MSVC, the Windows SDK, CMake and Ninja for the reference x64 build. Keep Windows-specific shell integration in the application. Add general capabilities such as accessible virtual lists, keyboard menus and multiple windows to Bare where needed. Use a narrow C ABI for any small C++ Windows bridge. Rust search binaries run separately and can be built with stable Rust/Cargo at the revision required by their lockfile.

| Component | Dependency and integration |
| --- | --- |
| Window, rendering, animation | Bare with its pinned SDL3 GPU backend, bundled fonts and generated shaders. Reuse Bare scrolling, text fields and background image loading. |
| Windows integration | Windows SDK Shell, COM/OLE for clipboard and drag/drop, UI Automation for accessibility, Win32 Unicode file APIs and directory change notifications. Use worker threads for shell calls that may block. |
| Search | goz service plus named-pipe client, ripgrep executable for text, Win32 enumeration plus SQLite for fallback locations. |
| Persistent state | SQLite amalgamation for settings, tabs, favorites, fallback index, transfer outcomes and watch history. Use schema migrations, transactions and a single write queue. [SQLite](https://sqlite.org/) |
| Media | mpv executable and JSON IPC for tracked external playback, LibVLC and matching plugins for the VLC helper, FFmpeg libraries or packaged executable for poster fallback. [VLC developers](https://www.videolan.org/developers/vlc/) · [FFmpeg](https://ffmpeg.org/) |
| Archives | Bundle the pinned 7-Zip engine and its matching native interface headers. Use its reader, writer and test operations behind the Bare archive UI. Include applicable LGPL/BSD notices, corresponding source distribution arrangements and the unRAR restriction for relevant components. [7-Zip distribution terms](https://www.7-zip.org/license.txt) |
| Distribution | Per-user installer with optional elevated search-service setup. Build with CPack and an open source installer backend such as NSIS. Package matching runtime DLLs, notices, source offers where applicable and a manifest of pinned versions, hashes, build flags and enabled codecs. [NSIS](https://nsis.sourceforge.io/) |

Keep preferences and history per Windows user. Provide controls to clear thumbnails, searches, recent locations and playback history independently. Cache evictions must preserve bookmarks and watch history. Use the current user token for previews and opens. Treat untrusted media and shell previews as fallible worker processes with timeouts. A worker crash produces a generic tile or error and leaves navigation usable.

## Performance and release acceptance

These are product targets to measure on a documented Windows 11 x64 reference PC with a local SSD, 16 GB RAM and hardware GPU acceleration. Publish cold and warm timings separately, including index size, count, hardware, power mode, display scale and shipped dependency versions.

| Scenario | Acceptance target |
| --- | --- |
| Filename search across one million indexed names | Warm p95 under 50 ms from keystroke to first visible page across at least 100 representative queries, including broad matches and no matches. Check expected results as well as latency. |
| Browse a local folder with 100,000 entries | Show first useful rows within 200 ms warm. Keep input responsive while sorting and reading metadata. Render only visible rows plus overscan. |
| Scroll and animate at 60 Hz | Target p95 frame time at or below 16.7 ms in both appearances. Measure with and without thumbnail workers. |
| Idle and startup | Aim for an interactive warm window within 300 ms. After settling, no continuous UI redraw. Report indexer memory, CPU and cold indexing time separately. |
| Media recovery | Pause at a known point in both players, close, reopen and resume within two seconds subject to seek precision. Kill a player and recover within one checkpoint. |

Test search updates after create, move, rename, deletion, journal loss and remount. Compare counts and paths against a controlled fixture with hard links, inaccessible directories and non-Latin names. Verify the address bar with quoted paths, ampersands in filenames, CMD built-ins, executable arguments, UNC folders and virtual locations. Test file operations across volumes with collisions, cancellation, full disk, locked files and disconnected shares. Verify keyboard-only navigation, Narrator selection announcements, visible focus, high contrast, DPI transitions and reduced motion. Run screenshots in both themes against the same folder, selection and window size.

## Delivery sequence

1. **Navigation** ships a Bare window in Normal mode with real directory enumeration, shell identity, tab history, keyboard selection and the editable address bar. Exit when the address-bar fixtures and large-folder benchmark pass.
2. **Search** integrates the index service, per-user fallback, scopes, query cancellation and status. Exit when search correctness, permissions and warm latency pass on the reference system.
3. **Daily file operations** adds shell actions, cross-app clipboard and drag/drop, split panes, bulk rename, transfers, conflicts and recovery. Exit when partial failures preserve user data.
4. **Media** adds poster caching, both player adapters, durable watch progress and Continue watching. Exit when the same file resumes across players, renames and app restarts.
5. **Final product** completes Liquid motion, accessibility, archives, installer, upgrade and uninstall. Verify feature parity between appearances and test on a clean machine with standard-user and shared-PC accounts.
