# Conqueror product specification

Conqueror is a standalone file manager for Windows 11, and from milestone 17 for macOS, for people who work across large drives, project folders and video libraries. A user can find a file while typing, open its containing folder in a second pane, move a selection with the keyboard, and resume a video from its thumbnail. The same workflows work in two appearances, Liquid and Normal. Windows continues to provide file associations, shell actions and permission prompts.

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

Use goz as the initial open source search backend. Its service builds an index from NTFS metadata and follows the change journal, so filename queries can use an existing index. It provides a named pipe for applications, query filters and volume status. Keep a persistent asynchronous client in Conqueror. Cap the first page at 100 rows, request additional pages as needed and discard replies for superseded queries. Rank exact names and prefixes first by default, with deterministic ties. Apply explicit user sorting across all matches before paging. Verify provider support for paging, ranking and cancellation against the pinned release and implement missing behavior in the adapter. [goz](https://github.com/mustafaahci/goz) · [Everything indexing model](https://www.voidtools.com/support/everything/indexes/)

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

Release tests exercise Explorer ↔ Conqueror copy and cut, Conqueror ↔ a second instance, bulk Unicode paths on a network share, folder trees, copy into a file-accepting mail composer, incoming virtual attachments, screenshot paste and Copy paths into a text editor. Repeat with the source window closed, the destination read-only, a collision canceled and clipboard ownership replaced during preparation. Check resulting bytes, source retention and cleanup.

## Bundled archive manager

Ship an archive manager powered by a pinned 7-Zip engine inside the Conqueror installer. Open an archive as a tab or a dedicated Conqueror window. The browser, creation sheet, password prompt, conflict dialogs and job history use the same Bare controls, shortcuts, focus rules and active Liquid or Normal appearance as the file manager. A clean machine must support the entire workflow after a single installation. Archive associations are opt-in.

| Action | Behavior |
| --- | --- |
| Compress selection | Offer Quick ZIP for sharing, Quick 7z for dense storage, and Compress… for custom settings. Show destination, output name, format, estimated memory and source count before starting. |
| Tune compression | Expose Store, Fast, Normal and Ultra presets, plus method, dictionary, thread limit, solid mode, split-volume size and encryption where supported. Offer AES-256 for 7z and ZIP, and filename encryption for 7z. Label encrypted ZIP compatibility and save presets without passwords. |
| Browse and modify | List, filter, preview, test integrity, extract selected entries or extract all. For writable formats support adding files by paste or drop, renaming and deleting entries. Publish a tested capability table. Include ZIP and 7z creation and updates, tar.gz creation and extraction, and RAR extraction. Explain unavailable actions in the UI. |
| Run jobs | Share the transfer panel with file operations. Show input bytes, output bytes, ratio, elapsed time and cancellation. Distinguish compression, verification and final commit. Allow opening the destination or copying the completed archive. |

Host the engine in a dedicated worker with a small native C++ adapter for callbacks, streaming and password prompts. Deliver passwords through private process communication and keep them out of command lines, logs and presets. Write new or updated archives to a sibling temporary output, verify before replacing an existing archive, and preserve the original on cancellation, worker failure or insufficient space. Stage multipart outputs together and track cleanup or recovery if publication is interrupted.

Before extraction validate destinations, absolute paths, parent traversal, links, device names and collisions. Enforce destination containment during writes as well as during preflight. Bound extraction by actual expanded bytes and available space. Prompt on conflicts and report partial results. Release tests round-trip a mixed Unicode directory tree, verify file hashes, interoperate with stock 7-Zip and Windows ZIP support for ordinary ZIPs, and cover wrong passwords, truncated archives, missing parts, unsafe paths, disk-full and cancel-during-update cases. Exercise these flows in both appearances. [7-Zip formats and encryption](https://www.7-zip.org/)

## Folder sizes at a glance

Show a folder’s recursive logical size in the same Size column as files, and beside or below its name in list and tile views. For example, Projects can show **12.4 GB** while an adjacent folder shows **860 MB**. Use adaptive decimal units by default (1 KB = 1,000 bytes, so a 2 TB drive reads 2 TB), with preferences for fixed GB or binary units; files, folders and drives always use the same units. The tooltip gives exact bytes, item count, calculation time and coverage. Sort by underlying bytes. Keep the selected row anchored as results arrive.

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

| Reported friction | Conqueror requirement and acceptance check |
| --- | --- |
| Users repeatedly disable date grouping or rebuild columns after reopening Downloads. [Microsoft Q&A discussion](https://learn.microsoft.com/en-us/answers/questions/3840386/completely-disable-file-grouping-always-everywhere?page=28) · [User reports about folder columns](https://www.reddit.com/r/Windows11/comments/1u7yvif/thirty_years_later_file_explorer_still_forgets/) | Offer “This folder”, “This folder and subfolders” and “All folders” when saving a view. An explicit folder override wins over inherited settings. Persist Group by None, columns, widths, density and sort order. Open Downloads through Home, a drive path and a restored tab after restart and verify the same view. |
| Frequently used tools are buried in a second context menu, and users report delays opening the first one. [Windows 11 context menu discussion](https://www.reddit.com/r/Windows11/comments/1vr5hbd/improving_file_explorer_context_menu_faster/) | Pinned actions appear on the first menu. Draw built-in actions immediately. Resolve slow optional providers outside the interaction path, reserve their positions while loading and keep keyboard focus stable. Inject a delayed provider and verify Copy and Rename remain usable. |
| Organizing a selection requires creating a folder and manually transferring the same items. [PowerToys feature request](https://github.com/microsoft/PowerToys/issues/3569) · [Independent duplicate request](https://github.com/microsoft/PowerToys/issues/28226) | Make Add to New Folder a built-in selection action with a configurable shortcut. From a keyboard selection, complete grouping with the shortcut, folder name and Enter. Undo restores the original locations. |

## Bare commands in the address bar

The address bar is also Conqueror's own command line. Bare commands start with `:` so they never collide with a path or a program: Windows 11 ships its own `edit.exe`, and the rules in the table above keep working unchanged, including `>` for CMD. Typing, completing, selecting a suggestion and restoring history never execute anything.

Every command is defined once in a command registry: its name, subcommands, typed arguments (path, URL, number, duration, peer, choice), help text and whether it changes files. The registry drives every surface that offers commands:

- **Dropdown.** Typing `:` lists commands. After a command, the dropdown shows its subcommands and the next argument's hint. Path arguments complete from the active folder, peer arguments from paired peers and URL arguments from the clipboard. Tab completes, arrows select and the resolved action is shown before Enter.
- **Command line features.** `:help` and `:help <command>`, history search with Ctrl+R, inline validation that keeps an invalid command editable, placeholders `{sel}`, `{dir}` and `{clip}` shown expanded before Enter, and an `@peer` suffix that runs a command on a paired Conqueror (see Conqueror network). Several commands in one entry or a multiline paste require review before execution.
- **Automation, the palette and menus** call the same registry entries, so a command behaves identically wherever it starts.

| Command | Result |
| --- | --- |
| `:edit <video>` | Open the video in the video editor. |
| `:coder [file]` | Open the code editor, with the file if given. |
| `:download <link> [@peer]` | Queue a download, on a paired peer if given. |
| `:download ui show` | Show the download manager window. |
| `:connect <url>` | Open a remote location in a new tab, such as `sftp://host/path`. |
| `:send <peer> [paths]` | Send files to a paired peer. Defaults to the selection. |
| `:copy`, `:move`, `:rename`, `:delete` | The file operations from Daily file operations, with the same conflict handling and Undo. |
| `:run <rule>` | Run an automation rule, with a dry run first when it changes files. |

More commands will be added. A command that changes files shows what it will do and records its operations in the file-operation journal, so Undo works as it does for the same operation started from a menu.

## Remote locations

Remote storage opens in ordinary tabs and supports the same browsing, search, preview, drag and drop, file operations and commands as a local folder. Supported locations: SFTP/SSH, FTP and FTPS, WebDAV, S3-compatible storage, SMB shares that are not mapped, phones over MTP with ADB as an optional faster path, and paired Conqueror peers. Open them from the address bar (`sftp://host/path`), `:connect`, or the sidebar's Network section, and pin them like folders.

Each location type is a backend of the file-operation layer from Daily file operations, not a separate interface. The backends run in the Rust remote process described under Implementation and dependencies. A backend declares what it supports; unsupported operations are hidden or read-only instead of failing midway. Store credentials in Windows Credential Manager per Windows user, never in settings or history. Transfers resume after a dropped connection. A move deletes the source only after the destination is verified. Conflicts, cancellation and partial failures follow the same rules as local operations. Remote thumbnails and previews are fetched only for visible items below a size limit, into the cache, and not at all on metered connections unless allowed. A disconnected location shows its last listing as offline instead of an error page.

## Conqueror network

Conqueror installs on a network can find each other and share files, folders, clipboard, playback and commands, with every transfer end-to-end encrypted. A paired peer is one more remote location.

**Setup is mandatory.** Network features are unavailable until the user completes setup with a username, which other people see, and a password of at least 12 characters. Before setup, Conqueror opens no listening socket and sends no discovery packets. Setup also asks who can see the user (everyone on this network, paired contacts only, or hidden) and defaults to private networks only. Setup creates an identity key pair per Windows user; the password, stretched with Argon2id, encrypts the private key locally and is never sent over the network. The identity unlocks with the password at startup or through Windows Hello. Sharing a folder, pairing a device, allowing remote commands and changing the trust list ask for the password again. A forgotten password cannot be recovered because no server holds a copy: a reset creates a new identity and contacts pair again. Setup says this plainly and offers to export a recovery file.

**Identity and pairing.** Each peer shows its username with an avatar and color derived from its key, so two people with the same name stay distinguishable. Pairing shows the same six emoji or digits on both screens for the users to compare. A paired peer that appears with a different key or a new name gets a visible warning. Guest access to a single share uses a one-time code checked with a PAKE (CPace or SPAKE2), so the code never crosses the network and cannot be cracked offline.

**Encryption.** Connections use a Noise XX handshake with ephemeral X25519 keys and mutual proof of identity keys, so every session has fresh keys. File chunks are encrypted individually with XChaCha20-Poly1305 and hashed so transfers resume and verify. A relay, if added, carries only ciphertext.

**Capabilities**, delivered in this order:

1. Discovery (DNS-SD through `DnsServiceRegister` and `DnsServiceBrowse`, with UDP multicast as fallback), pairing and quick send: drop files on a peer's avatar or use `:send`; the receiver accepts or declines.
2. Shared folders as tabs, with read-only or read-write permission per folder and per peer.
3. Clipboard sync and watch-progress sync, so Continue watching resumes on whichever machine opens next, and streaming a peer's video to the local player.
4. Commands on peers (`:download <link> @desktop`), automation across machines, and using a peer's remote locations through that peer without receiving its credentials.
5. Optional internet relay. Until then, peers on Tailscale or ZeroTier networks work by address.

**Defaults that keep it safe.** Remote commands are off and, when turned on per peer, limited to an allowlist of Bare commands. Received files get Mark-of-the-Web. Requests are rate-limited and logged per peer. The installer adds a firewall rule for private networks only. The protocol parser is fuzzed before release.

**LocalSend compatibility** is a separate opt-in switch available only after setup. LocalSend has no accounts and does not verify the other side, so those peers are labeled "LocalSend, not verified" and every incoming transfer needs acceptance.

## Code editor

Selecting a text or source file shows it in an editor inside the preview pane, editable in place, like an editable file link in a chat. `:coder [file]` opens the same editor in its own tab or window. The editor is drawn with Bare so it matches both appearances.

Version one includes syntax highlighting through tree-sitter, find and replace with regular expressions (PCRE2) in the file and across the folder, go to line and symbol, undo and redo, line numbers, word wrap, indentation detection, bracket matching, a minimap and multiple tabs. It opens remote and peer files through their backends. Later: multiple cursors, folding, LSP for completion and diagnostics.

The editor must never damage a file. Detect and preserve encoding, BOM and line endings. Save atomically by writing a temporary file and replacing the original with `ReplaceFileW`. Notice when another program changes the file and offer to reload or compare. Open very large files without freezing, read-only past a size limit, and show binary files in a hex view instead of decoding them.

## Automation

Users automate Conqueror with rules files and, when rules are not enough, Lua scripts. Rules live per Windows user as YAML files. Each rule has triggers, conditions and actions, and every action is a registry command, so anything typed in the address bar can be automated:

```yaml
name: Sort downloaded invoices
on:
  - folder: "%USERPROFILE%\\Downloads"
    event: created
if:
  name: "*invoice*.pdf"
do:
  - ":move {file} D:\\Documents\\Invoices\\{year}"
```

Triggers include a folder change (`ReadDirectoryChangesW`), a schedule, a hotkey, a context-menu entry, a finished download, a received transfer and a peer coming online. Conditions match name, type, size, dates, tags and the source peer. Lua scripts call the same registry and are run with a time limit.

A rule that changes files shows a dry run the first time and whenever it is edited. Its operations go into the file-operation journal for Undo, and every run is logged with its outcome. Rules can be paused individually or all at once. A rule or script that arrives from a download, an archive or a peer never runs until the user reviews and enables it.

## Download manager

`:download <link>` downloads anything it can: direct HTTP, HTTPS and FTP links with multiple connections, BitTorrent files and magnet links through aria2, and video and audio pages on the sites yt-dlp supports. For other HTML pages, Conqueror lists the media and links found and lets the user choose. `:download ui show` opens a download window in the style of a torrent client: a list of downloads with progress, speed, ETA, peers and seeds; a detail pane with files, trackers and peers; live speed graphs; and global and per-download speed limits, queueing, pausing and scheduling.

aria2 runs as a child process controlled through its JSON-RPC interface, which also supplies the graph data. aria2 and yt-dlp are installed on demand through winget, as for mpv. Finished downloads get Mark-of-the-Web, can trigger automation and can be sent to a peer. Downloads continue while the main window is closed if the user allows it.

## Video editor

`:edit <video>` opens a lightweight editor built on the ffmpeg executable, run as a worker process. The timeline reuses the player's seek-bar frames. Version one includes trim, split, cut and paste of segments on one track, joining clips, filters (crop, rotate, speed, color, audio gain and fades) and compression presets for size or quality. Cuts use stream copy when they fall on keyframes, which is instant and lossless, with an option to re-encode for frame-accurate cuts.

The editor never overwrites the original: it writes a new file next to it unless the user chooses Replace, which still goes through the file-operation journal. Export runs in the background with progress and cancellation, and a failed export leaves no partial file. Multiple tracks and transitions are out of scope for version one. Choose an LGPL or GPL ffmpeg build and ship its notices as for mpv.

## Explorer replacement and power tools

**Default file manager.** An opt-in setting, off by default, makes Conqueror open folders for the current Windows user: the default verb on `Directory`, `Drive` and `Folder` under `HKCU\Software\Classes`, and Win+E through the Home and This PC shell entries. Locations Conqueror cannot show (Control Panel, Settings pages, printers and other shell namespaces it does not render) are handed to Explorer with the original arguments, so nothing stops opening. A small launcher forwards each request to the running instance over a pipe and starts the app if none is running, keeping the warm window under the startup target. If the app is missing or fails to answer within a second, the launcher opens Explorer instead. The setting reverts with one click, the uninstaller removes every key it wrote, and Conqueror detects a Windows update that reset the association and offers to restore it without doing so silently. An optional tray presence keeps a hidden window ready. Run elevated once, the same setting can apply to every user on the PC through `HKLM\Software\Classes`, and per-user choices still win. Apps that call `SHOpenFolderAndSelectItems` or start `explorer.exe /select,` (Show in folder in browsers and other apps) reach Explorer whatever the registry says, so while the setting is on Conqueror listens for new Explorer windows through `ShellWindows` events, reads the new window's folder and selection, closes it and shows the same folder and selection itself. Windows that were already open, or that the user opened from Explorer, are left alone, and an exclusion list keeps chosen locations in Explorer. Conqueror never injects code into other processes, replaces the shell or edits Image File Execution Options. Open and Save dialogs in other apps are not replaced; a configurable hotkey switches a focused dialog to the active Conqueror folder.

**Compare, sync and cleanup.** Compare two folders, usually the two panes, by name, size, date or content hash, with filters and a tree of differences. Sync left to right, right to left or both ways from a preview of every copy, overwrite and deletion; it runs through the transfer engine, its journal and undo, and deletions go to the Recycle Bin. A duplicate finder groups files by size, then a partial hash, then a full hash, never reads online-only files without asking, treats hard links as one file and lets the user choose which copies to recycle. A disk space map shows a folder as a treemap from the folder-size scanner, with drill-down and the same partial and denied states.

**Tags and smart folders.** Color labels and free-text tags are stored in the state database against the file's volume and file ID, with path and fingerprint as the fallback as for watch history, so they follow renames and moves. They show as a column, filter with `tag:` in search and are optionally mirrored to the Windows property system where the format supports it. A saved search appears in the sidebar as a smart folder that reruns when opened. Typing in a folder filters it in place, separately from search, and column headers offer quick filters.

**Quick look and media tools.** Space opens a quick look over the selection with arrow keys to move through it: images including HEIC, AVIF and camera RAW where codecs exist, PDF, Office and other registered preview handlers, fonts, audio with a waveform, archive listings and text through the code editor's highlighting. The Properties pane reads and edits EXIF, IPTC and ID3 tags. Batch convert and resize images with a preview of names and sizes, writing new files unless the user chooses Replace.

**Developer tools.** In a git working tree, show each item's status and the branch and ahead or behind counts in the address bar, read through libgit2 or `git status --porcelain` off the UI thread. A terminal pane on ConPTY follows the active folder and uses the user's chosen shell. Properties computes SHA-256 and other hashes on demand and verifies against a hash on the clipboard.

**Safety and recovery.** When a file is in use, name the processes holding it through the Restart Manager and offer to switch to or close them. Show Previous Versions from volume shadow copies and restore points, and a Recycle Bin view with restore to the original folder. When access is denied, offer to retry that one operation through an elevated helper instead of restarting the app as administrator. Show OneDrive and other cloud files' sync state and offer Always keep on this device and Free up space.

**Workspaces, plugins and portable mode.** A workspace saves named sets of tabs, split layouts and pane locations, and switching restores them. Plugins add commands, columns, previewers and sidebar sections through the command registry and Lua, signed or explicitly trusted, and run with the same review rules as automation. A portable mode keeps state next to the executable and writes nothing to the registry or `%LOCALAPPDATA%`.

## Liquid and Normal appearance

Liquid uses Bare’s backdrop refraction on navigation, active tab, selection controls and floating panels. Keep filenames crisp over a stable surface. Tab changes slide the active indicator, sidebar and preview panes spring from their current width, button presses compress and release, and menus emerge from their invoking control. Apply a common motion system across all interactions. Suggested starting durations are 90–140 ms for feedback and 160–240 ms for panels. Retarget animations from their current position when input reverses. Keyboard focus and hit targets respond immediately. Recycled rows never inherit another file’s animation.

Normal reproduces the Windows 11 Explorer layout shown in the reference, using system colors, Segoe UI, compact command bar, familiar breadcrumb spacing, standard selection highlights and conventional menus. Match light and dark reference captures at 100%, 150% and 200% scaling. Both appearances share commands, sorting, shortcuts and persisted state. Switching appearance during playback or a copy preserves the operation. Follow system reduced-motion and high-contrast preferences in both modes. Offer opaque surfaces and a manual motion setting. Animate only while the scene changes.

## Theme switcher and Theme SDK

Add an Appearance page that previews, imports, applies and exports themes. Ship Liquid and Normal as built-in choices, and later Nexus, a third built-in theme made with the Theme SDK: dark neon glass, workspace tabs, a glowing breadcrumb, colour-coded folder tiles, live file previews, a storage and tag sidebar, an inspect panel with git details and a floating command dock (reference in `docs/design/nexus-reference.webp`). Nexus depends on the code editor, tags, git status, the terminal pane and the network, and hides any control whose feature is missing. Users can start from either appearance, change individual settings, save a named variant and switch themes live. Keep open tabs, pane locations, selection, focus and active jobs when applying or reverting a theme. Provide a way to restore the default before loading a custom theme at startup.

The Theme SDK supports redesigning the entire Conqueror-owned interface. Authors can replace component templates and rearrange interface regions across the file manager and companion windows, including tabs, toolbars, breadcrumbs, navigation, file views, previews, dialogs, menus, editors, transfers and player controls. Themes can define responsive layouts, typography, icons, colors, materials, spacing, density, animation and the appearance of interaction states. Bind controls to Conqueror's commands and view state so custom layouts retain keyboard navigation, accessible names, focus order and operation confirmations.

Publish a versioned package format with a schema, a component and command reference, starter themes and a preview and validation tool. Support partial overrides and complete themes, with light, dark, high-contrast and reduced-motion variants. Show validation and compatibility errors before applying a package, and reopen with the last working appearance if a saved theme fails to load.

## Cleaner

**What it finds.** The Cleaner finds space that the user can get back and gives the reason for each item. A versioned rule pack lists known locations with their owner app: shader caches (DirectX, NVIDIA, AMD, Intel, Steam and game engines), the caches of browsers and Electron apps, package manager caches (npm, pnpm, pip, uv, cargo, Go, NuGet, Gradle, Maven), and the caches, models and old sessions of AI tools (Hugging Face, Ollama, LM Studio, AI coding tools). Project detectors find build output from marker files, for example `target` next to `Cargo.toml`, `node_modules` next to `package.json` and `bin`, `obj` and `.vs` next to a solution, and prefer folders that git ignores. An orphan detector finds folders in `%APPDATA%`, `%LOCALAPPDATA%` and `%PROGRAMDATA%` whose app is not installed, installers of installed products, crash dumps and old logs. A staleness detector finds large files and folders that nobody used for a long time, from access and write times, the watch history and the recent files.

**Learned ranker.** A small model on the device sorts the candidates and writes the reason in words. Its inputs are features only: path tokens, owner app, size, file count, file types, ages and the detectors that matched. It never reads file contents and sends nothing off the device. It learns from the Keep and Clean decisions of the user. It is a hybrid of two models. A small neural network reads paths and file names, and finds caches that no rule lists. Gradient-boosted trees join its output with the numeric signals and give the score. An optional local language model can explain unknown folders. The model can move an item to Review. It can never mark an item Safe by itself, and it never removes an item.

**Safety.** Each candidate is Safe (a rule or detector says it is regenerable), Review (old, orphaned or suggested by the model) or Protected (never offered). Protected covers user documents, tracked files of git working trees, keys, password stores, wallets, game saves, virtual machine disks and the memory and settings of AI tools. The Cleaner does not follow junctions or symbolic links, counts hard links once, does not read online-only files and skips a cache while its owner app runs. A dry run shows the full list before each clean. Removed items go to the Recycle Bin or to a quarantine with a retention time, through the transfer engine and its journal, so Undo works. A permanent delete needs a separate confirmation with the size. A scheduled clean is an automation rule and cleans Safe items only.

**Engine.** The Cleaner is developed first as a separate, lightweight command-line tool, Ravager. It ships as one program file with the rule pack and the models inside, and it has no large runtime. Conqueror starts the program, reads its JSON output and builds the Cleaner view over it. In Conqueror the tool finds and scores only, and Conqueror removes the items through the transfer engine.

**Interface.** `:clean` opens the Cleaner view in a tab with groups, categories, sizes and reasons. The disk space map colours the candidates. Each item offers Clean, Keep and Keep always, and Keep always adds the path to an exclusion list.

## Cross-platform (macOS last)

Conqueror starts as a Windows 11 application. Milestone 6 puts all Windows code behind a platform interface, so later milestones stay portable. Milestone 17 brings Conqueror to macOS 14 and later, on Apple silicon and Intel. Milestone 18, the last milestone, comes after the port, so that the Open and Save dialog work covers both platforms. Linux comes after macOS. The same features, settings and saved state work on each platform, where the platform permits them.

Keep platform code behind a small C interface in the application: paths, enumeration, file identity, the folder watcher, file operations, trash, clipboard, drag and drop, shell actions and thumbnails. Bare supplies the window, rendering, input, the Liquid backdrop and accessibility on each platform. On macOS, use `getattrlistbulk` for enumeration, device and inode numbers for file identity, FSEvents for the watcher, `copyfile` and APFS clones for copies, the Trash for deletion, `NSPasteboard` and file promises for the clipboard and drag and drop, Quick Look for posters and Launch Services for "Open with". Use Spotlight and the fallback walk for search where goz is not available. Liquid looks the same on each platform. On macOS, Normal follows Finder conventions: the menu bar, Command shortcuts and the Finder sidebar. Ship a universal, signed and notarized app bundle in a disk image.

## Open and Save dialogs of other apps

A setting makes Conqueror the Open and Save dialog of other apps for the current Windows user. Setup turns it on by default, and the user can clear the option. When an app asks for a file or a folder (Save, Open, Open several files, Select folder), Conqueror shows its own picker over the app window in place of the Windows dialog. The picker offers all that the Windows dialog offers: the sidebar with the places that the app adds, Back, Forward, Up, the address bar, search, views, thumbnails, the preview pane, New folder, Rename, Delete, the shell menu and drag and drop, the file name box with autocomplete, the type list that adds the extension, the overwrite and create prompts, multi-select, folder selection, the property fields on Save, and the controls that the app adds to the dialog. The app gets the same items, type index, events and error codes as from the Windows dialog. On Windows, a per-user COM registration of the dialog classes loads a small Conqueror DLL that wraps the real dialog and asks the picker, which runs in a separate Conqueror process. Each failure falls back to the Windows dialog with the same settings, so an app never loses its dialog. Apps that Windows does not route through these classes, and elevated apps, keep the Windows dialog with the Folder jump. The setting reverts with one click, the uninstaller restores the earlier registry values, and Conqueror repairs a registration whose DLL is missing. macOS permits no replacement of another app's panel, so on macOS Conqueror attaches a panel beside the system panel that moves it to pinned, recent and open folders. The design is in `docs/plans/m18-file-dialogs.md`.

## Implementation and dependencies

Use C11 for the application and Bare UI, with MSVC, the Windows SDK, CMake and Ninja for the reference x64 build. Keep Windows-specific shell integration in the application. Add general capabilities such as accessible virtual lists, keyboard menus and multiple windows to Bare where needed. Use a narrow C ABI for any small C++ Windows bridge. Rust search binaries run separately and can be built with stable Rust/Cargo at the revision required by their lockfile.

Remote locations and Conqueror network are written in Rust for memory safety, because they parse data from other machines. They run as a separate per-user process, `ConquerorRemote.exe`, which Conqueror starts on first use. It speaks to the app over a private named pipe with a small, versioned, length-prefixed protocol, as the goz client does. The Rust process alone opens sockets, parses network data, holds credentials and holds the identity key. The C application never parses remote data and receives only listings, progress and file contents through the pipe. A crash in the Rust process marks remote tabs offline and restarts it without affecting local browsing. The Rust code forbids `unsafe` outside a single Windows-API module, pins dependencies in its lockfile, checks them with `cargo audit` and `cargo deny` in the build, and fuzzes every parser with `cargo fuzz`.

| Component | Dependency and integration |
| --- | --- |
| Window, rendering, animation | Bare with its pinned SDL3 GPU backend, bundled fonts and generated shaders. Reuse Bare scrolling, text fields and background image loading. |
| Windows integration | Windows SDK Shell, COM/OLE for clipboard and drag/drop, UI Automation for accessibility, Win32 Unicode file APIs and directory change notifications. Use worker threads for shell calls that may block. |
| Search | goz service plus named-pipe client, ripgrep executable for text, Win32 enumeration plus SQLite for fallback locations. |
| Persistent state | SQLite amalgamation for settings, tabs, favorites, fallback index, transfer outcomes and watch history. Use schema migrations, transactions and a single write queue. [SQLite](https://sqlite.org/) |
| Media | mpv executable and JSON IPC for tracked external playback, LibVLC and matching plugins for the VLC helper, FFmpeg libraries or packaged executable for poster fallback. [VLC developers](https://www.videolan.org/developers/vlc/) · [FFmpeg](https://ffmpeg.org/) |
| Archives | Bundle the pinned 7-Zip engine and its matching native interface headers. Use its reader, writer and test operations behind the Bare archive UI. Include applicable LGPL/BSD notices, corresponding source distribution arrangements and the unRAR restriction for relevant components. [7-Zip distribution terms](https://www.7-zip.org/license.txt) |
| Remote locations (Rust) | `russh` and `russh-sftp` for SFTP, `suppaftp` for FTP and FTPS, `reqwest` with `rustls` for WebDAV, `object_store` or the AWS SDK for S3-compatible storage, the `windows` crate for Windows Portable Devices (MTP), unmapped SMB through `WNetAddConnection2`, and Credential Manager; an optional `adb` executable. |
| Conqueror network (Rust) | `snow` for the Noise XX handshake; RustCrypto `argon2`, `chacha20poly1305`, `x25519-dalek` and `ed25519-dalek`; a CPace or `spake2` crate for guest codes; the `windows` crate for DNS-SD discovery and Windows Hello; `quinn` later for QUIC transport on poor networks. |
| Code editor | tree-sitter and its grammars for highlighting, PCRE2 for find and replace. |
| Automation | libyaml for rules files, Lua 5.4 for scripts. |
| Downloads and video editing | aria2 and yt-dlp executables installed on demand, the ffmpeg executable for the video editor. |
| Distribution | Per-user installer with optional elevated search-service setup. Build with CPack and an open source installer backend such as NSIS. Package matching runtime DLLs, notices, source offers where applicable and a manifest of pinned versions, hashes, build flags and enabled codecs. [NSIS](https://nsis.sourceforge.io/) |

Keep preferences and history per Windows user. Provide controls to clear thumbnails, searches, recent locations and playback history independently. Cache evictions must preserve bookmarks and watch history. Use the current user token for previews and opens. Treat untrusted media and shell previews as fallible worker processes with timeouts. A worker crash produces a generic tile or error and leaves navigation usable.

## Performance and release acceptance

These are product targets to measure on a documented Windows 11 x64 reference PC with a local SSD, 16 GB RAM and hardware GPU acceleration. Publish cold and warm timings separately, including index size, count, hardware, power mode, display scale and shipped dependency versions.

| Scenario | Acceptance target |
| --- | --- |
| Filename search across one million indexed names | Warm p95 under 50 ms from keystroke to first visible page across at least 100 representative queries, including broad matches and no matches. Check expected results as well as latency. |
| Browse a local folder with 100,000 entries | Show first useful rows within 200 ms warm. Keep input responsive while sorting and reading metadata. Render only visible rows plus overscan. |
| Scroll and animate at 60 Hz | Target p95 frame time at or below 16.7 ms in both appearances. Measure with and without thumbnail workers. |
| Idle and startup | Aim for an interactive warm window within 300 ms. After settling, no continuous UI redraw. Report indexer memory, CPU and cold indexing time separately. The editors, download manager, automation and network load on first use, so these targets hold with them installed but unused. |
| Media recovery | Pause at a known point in both players, close, reopen and resume within two seconds subject to seek precision. Kill a player and recover within one checkpoint. |

Test search updates after create, move, rename, deletion, journal loss and remount. Compare counts and paths against a controlled fixture with hard links, inaccessible directories and non-Latin names. Verify the address bar with quoted paths, ampersands in filenames, CMD built-ins, executable arguments, UNC folders and virtual locations. Test file operations across volumes with collisions, cancellation, full disk, locked files and disconnected shares. Verify keyboard-only navigation, Narrator selection announcements, visible focus, high contrast, DPI transitions and reduced motion. Run screenshots in both themes against the same folder, selection and window size.

## Delivery sequence

1. **Navigation** ships a Bare window in Normal mode with real directory enumeration, shell identity, tab history, keyboard selection and the editable address bar. Exit when the address-bar fixtures and large-folder benchmark pass.
2. **Search** integrates the index service, per-user fallback, scopes, query cancellation and status. Exit when search correctness, permissions and warm latency pass on the reference system.
3. **Daily file operations** adds shell actions, cross-app clipboard and drag/drop, split panes, bulk rename, transfers, conflicts and recovery. Exit when partial failures preserve user data.
4. **Media** adds poster caching, both player adapters, durable watch progress and Continue watching. Exit when the same file resumes across players, renames and app restarts.
5. **Final product** completes Liquid motion, accessibility, archives, installer, upgrade and uninstall. Verify feature parity between appearances and test on a clean machine with standard-user and shared-PC accounts.

Milestones 6 to 18 start only after milestones 1 to 5 have met their exit criteria.

6. **Platform layer** puts every Win32, COM and Shell call behind a small C interface in `src/plat/`, with Windows as the only implementation. Exit when no code outside `src/plat/` calls those APIs and Windows behaviour has not changed.
7. **Commands** adds the command registry, the `:` command dropdown, help, history and placeholders. Exit when every existing menu and palette action is reachable as a command and typing or completing never executes.
8. **Remote locations** adds the SFTP, FTP, WebDAV, S3, SMB and phone backends behind the file-operation layer. Exit when the file-operation tests pass against each backend, including a connection dropped mid-transfer.
9. **Conqueror network** adds mandatory setup, pairing, end-to-end encrypted transfers, shared folders, clipboard and watch-progress sync. Exit when nothing listens before setup, a fuzzed parser and a captured session reveal no file contents, and an interrupted transfer resumes and verifies.
10. **Code editor** adds the preview-pane editor and `:coder`. Exit when encoding, BOM and line endings survive a round trip on a fixture set and a crash during save leaves the original intact.
11. **Automation** adds YAML rules, triggers, Lua scripts, dry run and the run log. Exit when every action of a rule can be undone and an unreviewed rule never runs.
12. **Download manager** adds `:download`, aria2 and yt-dlp, and the download window with graphs. Exit when HTTP, torrent, magnet and video-site downloads complete, resume after a restart and carry Mark-of-the-Web.
13. **Video editor** adds `:edit` with trim, split, join, filters and compression. Exit when lossless cuts match their source streams and a cancelled export leaves no partial file.
14. **Explorer replacement and power tools** adds the opt-in default file manager, folder compare and sync, duplicates, the disk space map, tags and smart folders, quick look, git status, the terminal pane, hashes, locked-file and recovery tools, cloud file states, workspaces, plugins and portable mode. Exit when every folder-open path either reaches Conqueror or falls back to Explorer, turning the default off or uninstalling restores Explorer completely, and a sync of a fixture pair matches its preview and undoes cleanly.
15. **Theme switcher and Theme SDK** ships live theme switching, full interface customization and tools for creating and sharing themes. Exit when a third-party author can build and share a comprehensive theme using the published SDK, a second user can preview and apply it during an active transfer, and the themed interface passes keyboard, Narrator, high-contrast, reduced-motion, DPI and large-folder performance checks. Verify that an invalid package leaves a usable appearance available.
16. **Cleaner** builds a UI over the Cleaner command-line tool, which is developed first as a separate project, and adds `:clean` and the Cleaner view: the rule pack of known cache locations, the project detectors for build output, the orphan and staleness detectors, the hybrid ranker (a neural network and a tree model) on the device, the quarantine and the scheduled clean. Exit when the Cleaner finds all seeded Safe items on a fixture machine, offers no item of the protected fixture set, leaves the target of a junction unchanged, and every clean that is not a permanent delete undoes cleanly.
17. **macOS port** adds Bare on macOS and the macOS implementation of the platform layer for files, search, media and archives, and a signed, notarized app bundle. Exit when the macOS build passes the core tests on Apple silicon and Intel, the earlier milestone checks that apply pass on macOS 14 or later, and Windows behaviour has not changed.
18. **Open and Save dialogs** makes Conqueror the Open and Save dialog of other apps on Windows (opt-in) and adds the dialog panel on macOS. Exit when each app kind that the dialog classes reach shows the Conqueror picker for Open, Open several files, Select folder and Save and gets the same result as from the Windows dialog, a killed picker gives the app the Windows dialog, turning the setting off or uninstalling restores the earlier registry values exactly, and on macOS the panel moves the system panel of sandboxed and other apps.
