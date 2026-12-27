@AGENTS.md

# Claude guide to Conqueror

Read this file first. It has a map of the code, so you do not have to search the code to find where a
thing is. Open a source file only when you must change it, or when this map does not answer your question.
Do not read the full README.md (750 lines), HANDOFF.md (2,700 lines) or TASKS.md (700 lines). Read only the
section that you need, with `grep` and a line range.

## Keep this map current

This map is only useful when it is correct. All agents must keep it correct.

1. When you add, remove, move or rename a source file, change its row in the code map below.
2. When you add a feature that a user can see, add it to "What Conqueror offers".
3. When the map gave you an incorrect answer, correct the row in the same change.
4. When you had to search the code for something that the map does not show, add one short row or line.
5. Keep each row to one line. Put the details in the file header comment, not here.
6. Commit the map change with the code change that caused it.

## What Conqueror offers

Conqueror is a Windows 11 file manager in C11 on the Bare UI framework (`..\Bare`). The main features below
describe Windows. The Linux version has nearly all of them. The macOS 14 preview has a smaller set of features. See the macOS section of README.md.

- **Linux.** The features of Windows in X11 and Wayland, with packages for the common systems. The Linux section of README.md has the differences.
- **macOS preview.** Tabs, folder history, live refresh, search, copy, rename, Trash, Quick Look, media and ZIP or 7z creation and tests.

- **Appearances and themes.** Liquid uses glass that holds liquid: its level in the sidebar shows how full the drive is, and the dock fills during a copy. Normal uses the Windows 11 Explorer layout. Both follow the Windows theme and accent colour.
  Nexus (`:appearance nexus`) has a dark workspace, a storage gauge, folder tiles, file cards and an Inspect pane.
  All respect reduced motion and high contrast. Nexus also has an icon rail, a drive graph, sound waves and archive names on cards, and the commits of a file.
  Settings > Appearance shows the themes (also Compact, Ember, Ink, Paper) and changes the accent, corners, row height and more. A theme is one
  `.cqtheme` file without code: `:appearance use|try|import|export|save|back|folder`, `Conqueror.exe --check-theme <file>`. The SDK is `docs/theme-sdk/`.
  Ink is one plain sheet: the line under a name shows its size next to the largest item, and the processor draws the window, so the app needs about 50 MB (`docs/notes/memory.md`).
- **Profiles.** At the first start a panel asks what the PC is for: Everyday, Programmer, Media fan, Creator, Student or office, Gamer, Power user,
  one or more. A profile sets start values, columns, panes, the tools and width of the sidebar and the order of Home, and removes no feature. Settings > Profiles shows what
  changes, keeps what the user set, and goes back. `:profile [use|add|remove|none|setup]`. Home has a block Tools for the profiles.
- **Sidebar.** Groups that collapse, move and hide (right-click, or the X of a header): Recent, Pinned, Smart folders, Devices, Tools,
  Network, Recycle Bin and plugin sections. Tools has a row for each tool (Clean, Disks, Downloads, Games, Library, editors, Terminal and more).
  Settings > Sidebar brings them back and sets one of four widths. `:sidebar [show|hide|size|collapse|expand|reset]`.
- **Fast start (Windows).** One hidden process waits for the next start, so a new window opens almost at once (Settings > Startup, on by default).
- **Updates and About.** Settings > About (`:about`) shows the version, licenses and links. An installed copy checks GitHub once a day, checks the SHA-256 of the setup program and installs it when
  Conqueror closes. A switch turns this off. `:update` checks now. Other copies and Linux only show a new version.
- **Search in Settings.** The field above the sections (Ctrl+F) finds a setting by its words, also "night" or "animation". Enter opens its page at the row and marks it.
  `:settings <words>` does the same.
- **Window size.** A new window has the size of the window that closed last, also maximized.
- **Navigation.** Tabs (drag between windows), split panes, Back, Forward, Up (also the mouse side buttons), a
  breadcrumb address bar, pinned folders (drag a folder to the Pinned section to pin it), a folder tree under
  drives and pins (chevrons), a Recent section of the folders opened last, This PC, saved folder views (a layout
  change is kept for its folder, as in Explorer), and the session restored at start. F11 shows the window on the
  whole screen. Removable drives have Eject. Ctrl+click, middle-click and the right-click menu open a folder or a tool
  (Library, Recycle Bin, Downloads) in a new tab, and Ctrl+Enter does it in the palette. Each tab keeps its own tool.
- **Repositories on Home.** The Git repositories used last, with the branch, the number of local changes and the age. A click opens
  the folder. The right-click menu has Git timeline, Open with Code, Find in folder and Remove from this list. `:repos [name]`,
  `:repos remove`, Settings > Layout > Home.
- **List layouts.** Details, List, Content, and Thumbnails in three icon sizes. Group by (name, type, date, size),
  a column chooser (right-click the header), columns that the user drags to a new place, item check boxes, a
  Details pane (Alt+Shift+P), and a switch for file name extensions.
- **Views that match the content.** A folder of mostly pictures or videos opens as thumbnails and a folder of songs with covers, when it has no saved
  view (Settings > Files, off until a profile or the user turns it on).
- **Photo columns.** Rating (stars), Dimensions and Date taken in Details (off until the user selects them in the header menu),
  with Sort and Group by. Stars in the right-click menu and `:rate 0..5` write the rating to the file, with Undo. Thumbnails show
  the stars, and `rating:>=4` works in search and in the folder filter.
- **Address bar as a prompt.** Paths, `%VARS%`, programs (`ffmpeg -i clip.mp4`, `>git status`) with completion
  of options from the help text, and `:` commands. Only Enter runs a command.
- **Command palette (Ctrl+K).** All actions come from one command registry, with their shortcuts.
- **Search.** Name search with a query syntax, filters and ranking, content search through `rg.exe`, and
  search scopes: this folder, selected folders (Home, Ctrl+Shift+F) or all drives (This PC). Content search also finds
  text in PDF, Office and OpenDocument files, with the page, slide or sheet (Settings > Search). The text stays in a
  cache that the user can clear or turn off.
- **File operations.** New folder, New text document, Rename, Delete, Cut, Copy, Paste with Explorer and other
  apps, drag and drop (with the right-button menu), shortcuts (Create shortcut, Paste shortcut, Alt-drag), conflict
  sheets, a transfer panel, bulk rename and Undo (Ctrl+Z). A click on the panel shows the details: the time left, a graph of the
  speed, the files that go now (`:transfer details`). Copies of new files on local drives use a fast engine with several threads (Windows).
- **Instant files.** A large copy shows all its files at once and any program can open them. The bytes follow, also after
  Conqueror closes (Settings > Files, "Use large copies right away"). Windows (NTFS) and Linux.
- **Seeds (`:shrink`, `:seeds`).** A file with another copy (a file, an item of an archive, a download link) gives its space back and keeps its
  name and size. The bytes come back when a program opens it, and each block is checked. The view has sources, a safety mark, Bring back, Check
  sources, deleted seeds and an activity log. Seed packets (`.cqseeds`) make the files on a different PC from links. Windows (NTFS) and Linux.
- **Archives.** Archives open as folders. Extract, test, add, Quick ZIP and Quick 7z run through 7-Zip in a
  separate process (`ConquerorArc.exe`) with a recovery journal.
- **Folder sizes.** Folder sizes in the list and Tree (View > Tree, `:view tree`, `:diskmap`), a saved per-folder nested disk map with smart caching and live watch updates, file open (double-click/Enter), Quick look (Space), Preview/Details/Inspect pane, zoom, type filters, files by size, right-click actions and drag and drop.
- **Storage graph (Ctrl+Shift+U, `:storage`).** A row above the file list with the used space over time, for the open folder, a drive (with its
  maximum) and This PC. In a repository, a drop-down changes between it and the Git timeline (Git is first for Programmer, the graph for Power user). The past is an
  estimate from file dates (dashed), then a record. The large view has Total, Folders, Types, Changes and Calendar, a log, periods, a
  forecast, a limit, notes, a daily record and a CSV export.
- **Media.** Video posters and lengths, watch history with Continue watching (also a block on Home), and mpv, VLC or Conqueror
  Player (`ConquerorPlayer.exe`, libmpv with an audio visualiser). Cover art for songs: from the file, a picture
  next to it, the internet, or "Add cover art" in the right-click menu.
- **Library (`:library`).** Films, series by season and music by artist and album, from the folders that the user chooses. It is a row in the
  sidebar (switch `side.library`). It reads names and tags on a worker, updates while it is open and never changes a file.
- **Document previews (Alt+P, Windows x64).** Page one of a PDF, a presentation cover or an Office or OpenDocument excerpt.
  Enter and double-click use the default app.
- **Quick look (Space).** Images, PDF and Office through preview handlers, fonts, audio, archives and text.
  It also has a metadata editor (EXIF, IPTC, ID3) and a batch image convert and resize.
- **Code editor (`:coder`).** Tree-sitter syntax colours, find and replace in folders (PCRE2), a diff, a hex
  view, a large-file view and a safe save that keeps the encoding, the BOM and the line endings.
  Lines that are different from the last commit have marks at the line numbers, in the minimap and in an overview strip, also in the
  preview pane. Alt+F5 and Alt+Shift+F5 go through them. `:coder changes|next-change|previous-change`.
- **Automation.** YAML rules with triggers, Lua scripts, a dry run, a run log and undo.
- **Remote locations.** SFTP, FTP, WebDAV, S3 and phones (ADB, MTP) as folders in tabs, through
  `ConquerorRemote.exe` (Rust).
- **Conqueror network.** Paired devices, encrypted transfers, shared folders and sync. A paired device can get a message when a backup, clone, restore or erase ends.
- **Download manager (`:download`).** aria2 for files, torrents and magnet links, and yt-dlp for video pages.
- **Video editor (`:edit`).** Trim, split, join, filters and compression through ffmpeg, with hardware
  encoders and an export queue.
- **Power tools.** Compare and sync folders, duplicate files, tags, colour labels and smart folders, a Git
  column with the branch, a terminal pane (ConPTY) and a Hashes sheet (MD5, SHA-1, SHA-256).
- **Git timeline (Ctrl+Shift+G).** A strip of the commits above the file list in a repository. The marks near the
  cursor grow slightly, a card shows the author and the change, and the wheel zooms the time scale. A click
  opens the large view (80% of the window): the commit, its files and the diff, filters for authors and "This folder".
  Ctrl+F finds a subject, author, email, hash, tag or local date in the loaded commits. Enter finds the next match.
  Shift+Left or Shift+Right compares two commits. Now shows staged, unstaged, untracked and conflict counts.
  Ctrl+G switches to the graph of branches, tags and merges. Select a row or use its menu to see its ancestors.
  Ctrl+B opens a read-only snapshot. Ctrl+P searches paths below the current folder. Enter opens a folder and Backspace goes up.
  Compare a file to HEAD, see its history or save a new copy. The diff has Split, Words, Ignore spaces and hunk navigation.
  Create a local branch or lightweight tag at the selected commit. Review new hashes before a history edit.
  Open at commit opens a temporary shallow clone in a new tab. Back to latest returns to the original folder.
  Use Older and Newer for pages of 5,000 commits. Snapshots show images and play short audio and video files.
  Tools (Ctrl+T in the large view) shows the dashboard, rebase plan, split, historical edit, cherry-pick and revert.
  Choose New branch or Current branch for history edits. Merge editor stages and writes the resolution.
  Tools can stage individual lines, recover changes, manage remotes, stashes, worktrees and submodules,
  and open links or fetch reviews from GitHub, GitLab and Forgejo.
  An amber dot shows local changes. Pink outlines show unpushed commits, violet dots show merges and blue diamonds show tags.
  Edit message, Edit author (with an optional UTC date) and Squash preserve the work tree. Ctrl+Z undoes and Ctrl+Y redoes a local edit.
- **Safety and recovery.** The names of processes that lock a file, an elevated helper for one operation,
  the Recycle Bin, previous versions and the cloud file state.
- **Open and Save dialogs of other apps.** A setting (Settings > Startup; setup turns it on) shows the Conqueror picker in place of the Windows dialog.
  A DLL does it in the app. The background helper catches the Windows dialogs that still open. Without an answer from the picker, the app gets the Windows dialog. See `docs/notes/file-dialogs.md`.
- **File picker.** Optional file and folder selection inside Conqueror. Explicit callers use `--picker open|multi|folder|save`.
- **Default file manager.** An opt-in setting that opens folders in Conqueror in place of Explorer
  (`ConquerorOpen.exe`). It is off in the app until the user sets it, the installer offers it, and one click turns it off. "Show in folder" of other apps
  selects the file in Conqueror.
- **File Explorer (Windows, Settings > Startup).** Conqueror can restart the taskbar and the desktop when they use too much memory (Off, Ask, Automatic; a limit;
  only at a safe time), and tells about a new drive in place of AutoPlay. `:fm restart`, `:fm memory off|ask|auto`.
- **Clean (`:clean [folder]`).** Ravager finds caches, build output and old files. Five levels (Surface, Mid-level, Deep, Extreme, All; keys 1 to 5; a level marks all that it shows),
  search, sort, Group by (category, app, drive, project, level), right-click menus, "Why is it here?" and keys. A dry run and a
  confirmation sheet come first. Caches that apps make again are deleted permanently and at once (Windows; the sheet and Settings change this). Other items go to
  the Recycle Bin, with Undo. The screen shows the time left. It can empty a full Recycle Bin and close the apps that use an item, after a question. Rules: `:clean safe`, `:clean auto <level>`.
  "Find space to clean here" is in the right-click menu of a folder and of a sidebar place. Home shows "Find space" on a full drive.
  A space bar, a history of the cleans, Settings > Clean, and "Clean this every week" (a rule with `:clean auto`, safe items only, with Undo).
- **Games (`:games`).** The installed games of Steam, Epic Games, GOG and Xbox, and games without a launcher (usual game folders, added folders,
  and programs that the user adds by hand). Size, drive totals, cover, last play and play time, with Play, mods, saved games, Show in Tree and Uninstall.
  Covers and details come from the Steam store (switch in Settings > Playback). Home shows the games played last (`home.games`).
- **Disks (`:disks [drive]`).** One bar for each disk with its partitions, free space, health and temperature. Sheets to format, rename, resize, delete and make
  partitions, set up or clone a disk, give a drive more space, and save or restore an image. Each shows a plan first, and a loss of data needs a word from the user.
  Rules, scripts and plugins cannot use these commands. The right-click menu of a drive has "Manage disk", Format, Rename, BitLocker and "Disk tools". Without disk writes, Format and BitLocker open the windows of Windows (`:drive format|bitlocker|optimize|disconnect`).
  The page Health has the values, graphs over time and the life of an SSD. The page Tools only reads: facts, partition table, boot sector, sectors,
  a map of files, the file in a sector, a surface scan, a speed test, self-tests, a check of the file system, system events and reports (text, HTML, JSON).
  The page Copy (`:disks copies`) copies, moves or mirrors files with a check of each file by its hash, to one or more targets, with pause and a continue
  after a restart. It also copies camera cards into a folder for each date, and makes and checks hash files. "Copy with a check" is in the right-click menu.
  The page Backup (`:disks backups`) has jobs that save files or a disk each day, week or month, or when a drive connects, with rules for old backups, a password and a check.
  It shows each backup as folders, what changed, and all versions of a file, and gives files back. `:disks run <name>` and `Conqueror.exe --job <name>` start a job. A backup can run before the PC turns off (`:disks shutdown`).
  The page Images (`:disks images`) saves a disk or a partition as one file (Conqueror image, VHDX, VHD or raw), also while Windows runs, shows its files and what changed, reads VDI, E01 and Clonezilla, copies
  single files from it, checks and converts it. `:disks files` shows and copies the files of a partition that the system can't open (ext4, XFS, Btrfs, HFS+, APFS), and never writes to it. It makes virtual disks and ISO files, and starts an image in a virtual PC (VirtualBox) without a change to it. An image goes to a remote location and comes back (`:disks remoteimage`), and a copied disk can start in a virtual PC as a test (`:disks trial`). "Open image" is in the right-click menu of an image file.
  Clone (`:disks clone`, `:disks clonepart`) copies a disk or a partition to one or more disks, with new sizes and a check. An MBR disk can become a GPT disk on the copy. An image goes back to a disk with Restore. `:disks compare` compares two disks.
  The group Care in Tools has TRIM (with the weekly optimization of Windows), defragmentation of a hard disk, the write cache, the compression of a folder,
  the space that Windows keeps (with hibernation), Dev Drive and BitLocker (`:disks defrag|cache|compress|keeps|devdrive|bitlocker`, Windows).
  "Partition table" in Tools saves the table as a file and puts it back. Five guides (`:disks guide`) show the steps to a new SSD, for a failing disk, a full C:, practice on a virtual disk and the sale of a PC.
  Tools also changes the type, name, marks and serial number of a partition (`:disks part`, `:disks serial`), changes a primary partition of an MBR disk to a logical one and back (`:disks logical`), formats large drives with FAT32 (`:disks fat32`), gives one or more disks a new
  layout (`:disks layout`) or removes all partitions (`:disks clear`). Its group Care has TRIM, offline and read-only, a drive in a folder, noise and power, and the stop of the motor.
  Repair damage (`:disks fix`) repairs a partition table, a boot sector or a file table from the copy on the same disk, and takes a repair back. Start check (`:disks starts`) tells if a PC can start from a disk.
  Rescue system on this PC (`:disks rescuemenu`, Windows) puts the system of a rescue stick on a partition and into the start menu. The rescue system connects network folders and loads drivers from the stick.
  How this PC starts (`:disks pcstart`) changes the start entries of UEFI and makes new start files for Windows.
  Start PCs over the network (`:disks netboot`, Windows): PCs start the rescue system from this PC without a stick, and get one disk image after the user enters their code.
  Windows for a new PC (`:disks newpc`) makes the standard disk drivers of a restored Windows start on other hardware, and adds drivers from a folder.
  `:disks move|split|merge|cluster|convertfs|convert` change partitions and keep their files, and `:disks repair` corrects a file system.
  A list of planned changes runs more than one change of a disk after one confirmation.
  Erase (`:disks erase`) writes over a disk, a partition or free space, checks it and saves a certificate. `:disks erasefiles` and `:disks erasefree` overwrite files and the free space of a drive. Start stick (`:disks stick`) makes a stick for Windows, Linux or a Raspberry Pi from an ISO file or an image.
  One stick can start several systems from ISO files and keep the changes of Ubuntu and Debian (`:disks multistick`), and Windows can go on a USB disk (`:disks winusb`, Windows).
  Rescue (`:disks rescue`) copies all that a damaged disk can still read into an image. Recover files (`:disks recover`) finds deleted and lost files and lost partitions, and copies the files to another disk.
  On Linux, Encryption (`:disks encrypt`) unlocks and locks LUKS and BitLocker drives and changes a LUKS password, and Format can encrypt a drive with a password (LUKS2).
  Storage pools (`:disks spaces`, Windows) shows and changes the pools of Storage Spaces, Network disks (`:disks iscsi`) connects a disk of a server or a NAS, and `:disks basic` (Windows) changes a dynamic disk to a basic one with its files.
  RAID and volumes (`:disks volumes`, Linux) shows and changes RAIDs, LVM groups with snapshots and Btrfs subvolumes, checks Btrfs and ZFS, and opens a drive in a folder at each start.
  Before each change, Conqueror saves the partition table. Tools > Partition table > Restore puts it back.
  Tools > Disk jobs (`:disks log`) is the log of each change, step by step. Conqueror tells about a new disk, a full drive and worse health (Settings > Files, "Messages about disks").
- **Folder icons.** Folder colours, emblems or your own picture, from the Change icon sheet.
- **What you are (`:whoami`).** The status line shows a title for the user, for example "Programmer 71%", from 80 titles.
  It comes from file names, programs and commit subjects, and all work is local. The sheet shows the reasons and all titles.
- **Workspaces, plugins and portable mode.** Named sets of tabs and panes (`:workspace`), Lua plugins that add
  commands, columns, previews and sidebar sections after a review (`:plugin`), and a portable mode that keeps all
  state next to the program (`:portable`).

The full requirements are in PRODUCT_SPEC.md. The milestone order is in its "Delivery sequence" section.

## Programs that the build makes

| Program | Source | Job |
|---|---|---|
| `Conqueror.exe` | `src/main.c` and all of `src/` | The file manager |
| `ConquerorDoc.exe` | `src/doc_worker.c`, `src/doc_text.c`, `src/plat/win/apps/doc_pdf.c` | One document preview, or the text of documents for the content search, with miniz or PDFium |
| `ConquerorArc.exe` | `src/arc/worker.c`, `src/arc/engine.c` | One archive job in its own process, with `7z.dll` |
| `ConquerorInstant.exe` | `src/instant_helper.c`, `src/instant.c`, through `cmake/instant.cmake` | The copies of instant files. It lives on when Conqueror closes |
| `ConquerorSeeds.exe` | `src/seed_helper.c`, through `cmake/seeds.cmake` | The bytes of the seeds. It runs from sign-in while there are seeds |
| `ConquerorPlayer.exe` | `src/play/` | Conqueror's own video player (libmpv) and the visualiser |
| `ConquerorVLC.exe` | `src/plat/win/apps/vlc_helper.c` | The VLC playback helper (LibVLC 3.0) |
| `ConquerorDialog.dll` | `src/plat/win/apps/dialog_shim.c` | The Open and Save dialogs of other apps (64-bit and 32-bit) |
| `ConquerorOpen.exe` | `src/plat/win/apps/fm_helper.c`, `dialog_catch.c`, Linux: `src/plat/linux/apps/open_helper.c` | The default file manager launcher, with the shell window for "Show in folder" |
| `ConquerorAdmin.exe` | `src/plat/win/apps/admin_helper.c` | The elevated helper for one copy, move, delete or rename, and the session of the disk manager |
| `partmove.exe`, `ssdclone.exe` | disk-manage 0.6.6 (Rust) with our patches, through `cmake/disks.cmake` | The disk engines. Only `ConquerorAdmin.exe` starts them |
| `ConquerorDisk.exe` | `disk/src/` (Rust), through `cmake/disk_reader.cmake` | The disk reader: facts, health, scans, speed, tables and file systems. It never writes to a disk. With `copy` it is the engine of the copies with a check |
| `ConquerorDiskWrite.exe` | `disk/src/write/` (Rust), through `cmake/disk_reader.cmake` | The disk writer: clones, restores, tables, comparisons, changes of partitions, new layouts, FAT32, erases and start media. Only `ConquerorAdmin.exe` starts it, after a check of its SHA-256 (`docs/notes/disks-write-protocol.md`). On Linux, `pkexec` starts it with `session` |
| `ConquerorRemote.exe` | `remote/src/` (Rust) | Remote locations, the network and downloads. The only process with sockets |
| `ConquerorContext.exe` | `context/src/` (Rust), through `cmake/context.cmake` (only with `CONQUEROR_DEV_TOOLS=ON`) | The context engine: `profile` reads AI agent session traces and reports tokens, cost and their causes. No network code |
| `ravager.exe` | `..\Ravager` (Go), through `cmake/ravager.cmake` | The cleaner tool behind the Clean screen: scan, clean to the Recycle Bin, feedback |

## Build and test

```powershell
cmake -S . -B build-msvc -G "Visual Studio 17 2022" -A x64
cmake --build build-msvc --config Release --target Conqueror
ctest --test-dir build-msvc -C Release
```

- Bare must be in `..\Bare`. Use `-DBARE_DIR=<path>` for a different folder.
- On Linux: `cmake -S . -B build-linux -G Ninja -DCMAKE_BUILD_TYPE=Release`, `ninja -C build-linux`, `ctest --test-dir build-linux`. Packages:
  `packaging/linux/all.sh`. See the Linux section of README.md.
- On macOS, see README.md for the universal build, the tests and the `mac_dmg` target.
- Use a separate build folder for each task (for example `build-m14-git`). Many build folders already exist.
- The headless tests are `tests/test_<name>.c`. To add a test, add `<name>` to the `foreach` list near
  line 491 of `CMakeLists.txt`. The remote, video editor, visualiser and cover tests are in `cmake/*.cmake`.
- `tests/test.h` has the test macros. The `tools/make_*_fixture.ps1` scripts make disposable fixture folders.
- The `check_plat` target fails the build when code outside `src/plat/` includes a Windows header.
- The `check_text` target and test fail when app text breaks a rule of `docs/notes/product-voice.md`.
- The `source_paths` test fails when a Release program holds a folder of this computer. Add each new program to it.
- `-DCONQUEROR_DEV_TOOLS=OFF` makes a production build: no `ConquerorContext.exe` and no sample data for captures.
  `tools/make_installer.ps1` sets it.
- `-DCONQUEROR_DISK_WRITES=OFF` makes a Disks view that only looks at disks (`src/disks_release.h`). `tools/make_installer.ps1` sets it, unless
  you give `-DiskWrites`.
- `-DSPLORER_ARCHIVES=OFF` builds without 7-Zip. `-DSPLORER_SHIP_FFMPEG=OFF` downloads no ffmpeg.

## How to do common changes

- **Add an action.** Add an ID to `src/ui_commands.h` and one row to the `table[]` in `src/ui_commands.c`
  (group, word, label, help text, shortcut, icon, flags, arguments). Put its code in the `switch (id)` of the
  same file. Menus, the palette, the toolbar and the `:` line then find it. Call it from code with `ui_cmd`.
- **Add a Windows call.** Declare a `plat_*` function in `src/plat/plat_<area>.h`. Write it in
  `src/plat/win/<area>.c`. The build finds a new file in `src/plat/win/` by itself.
- **Add saved state.** Read the caller rules in `src/db.h`, then add the table to `src/db.c`.
- **Add UI text.** Take words that are different on each system from `src/words.h`. Follow `docs/notes/product-voice.md` (rules and terms for all areas). Take the words from the
  wording note of the area in `docs/notes/*-wording.md`. `tools/list_text.ps1` lists the text that is in the code.
- **Add a setting.** Add it to its section in `src/ui_settings.c`. The search of Settings finds each row of `toggle`, `choice` and `action` by itself.
  A row that you draw in a different way must call `ui_settings_note`.
- **Add a test with a disk name.** Put its name into `disk` or `no_disk` in `tools/ci/tests.json`, with the reason. Without it, the workflows stop.
- **Use a newer Bare or Ravager.** Push it, then put its commit into `.github/pins.env` in the same change.
- **Change the version.** Do not write the bump number by hand: `docs/notes/ci.md` has the steps.

## Code map

All paths are in `src/` unless the row shows a different folder. A `ui_*.c` file draws and handles input.
The file with the same name and no `ui_` prefix has the model and the workers, without Bare or Win32.

### Core, window and frame

| File | Job |
|---|---|
| `main.c` | The window, the frame loop, global shortcuts and the command line (`Conqueror [folder]`, `--disks` opens the Disks view, `--job <name>` starts a backup job) |
| `app.h` | The shared app state (`App`, `Tab`) that all `ui_*.c` files use |
| `theme.c`, `theme.h` | The theme format: the lists of colours, sizes and parts, parse, write and contrast (`tests/test_theme.c`) |
| `ui_theme.c`, `themes/`, `cmake/themes.cmake` | Built-in and own themes, the start guard, the `:appearance` commands and the Appearance page of Settings |
| `ui_nexus.c` | The icon rail, the drive graph, the shape of Inspect, the commit graph of a file and tag chips (theme parts) |
| `cardfacts.c`, `cardfacts.h` | The worker for file cards: sound waves, names in ZIP and TAR, and the speed of a drive (`tests/test_cardfacts.c`) |
| `nexus_art.c`, `nexus_art.h` | Pixels of the Nexus folder, graphs and the sloped panel, and the kind of a folder (`tests/test_nexus_art.c`) |
| `look.c` | Liquid, Normal and Nexus: style changes between frames, colours, glass (`liquid_glass`), the liquid (`ui_vessel`), motion and shared widgets |
| `ui_chrome.c` | The tab strip, the window buttons, the tool bar and the address field |
| `ui_panels.c` | The main panel, dock, command bar, status line, menus and preview pane (Inspect in Nexus) |
| `ui_side.c`, `ui_side.h` | The navigation pane: the groups and their headers, the rows of the tools, the folder tree, Nexus storage rings and tag filters |
| `sidebar.c`, `sidebar.h` | The model of the sidebar: which groups and tools are on, collapsed groups, their order, the width (`tests/test_sidebar.c`, `docs/plans/m28-ui-upgrade.md`) |
| `side_tree.c` | The model of the sidebar folder tree: open nodes, subfolders read on a worker, natural sort |
| `ui_home.c` | The Home dashboard (Liquid), with "Find space" on a full drive |
| `repos.c`, `repos.h` | The repositories of Home: saved visits, the scan next to them, HEAD, `git status`, on two workers (`tests/test_repos.c`, `docs/plans/m23-home-repositories.md`) |
| `ui_repos.c` | The block "Repositories" of Home (all looks), and `:repos` |
| `ui_continue.c`, `ui_continue.h` | Continue watching on Home (switch `home.continue`), a check of the file before play (`ui_play_checked`), the picture of a video |
| `ui_library.c`, `ui_library.h` | The Library view (`:library`, the row in the sidebar): Films, Series, Music, the pages of a series and an artist, the folder sheet |
| `ui_files.c` | The file list: details, list, content, thumbnails, group headings, check boxes, folder states, This PC, Nexus folder tiles and file previews |
| `cols.c`, `cols.h` | The columns of Details (`COL_*`) and the saved forms of their order, widths and visibility (`tests/test_cols.c`) |
| `ui_nav.c` | Keyboard movement in the sidebar, Home, This PC and the menus |
| `ui_edges.c` | Panel edges that the user drags, and the width of the sidebar |
| `ui_tabdock.c` | Tabs that the user drags in the tab bar and between windows |
| `ui_context.c` | The right-click menus (`items_menu`, and `drive_menu` for a drive) |
| `pickmsg.c`, `pickpipe.c`, `docs/notes/dialog-protocol.md` | The messages and the pipe between the dialog DLL and `Conqueror.exe --picker --pipe` (`tests/test_pickmsg.c`) |
| `plat/win/dialogs.c` | The per-user registration of the dialog DLL, and its state for Settings |
| `plat/win/apps/dialog_shim.c`, `cmake/dialogs.cmake`, `cmake/dialog32/` | `ConquerorDialog.dll` (64-bit and 32-bit): the proxy around the Windows dialog, with its fallback |
| `plat/win/apps/dialog_catch.c`, `dialog_catch.h`, `dialog_wire.h` | In `ConquerorOpen.exe`: hides each Windows dialog that the DLL does not get, shows the picker and gives the answer to the dialog. `dialog_wire.h` is the pipe code of the DLL and the helper (`tools/test_dialog_catch.py`) |
| `tests/test_dialogs.c`, `tests/dialog_host.c`, `tools/test_dialogs.ps1`, `tools/test_dialogs_browser.py`, `tools/test_setup_dialogs.py`, `tools/test_setup_locked.py` | The DLL without a registration, a native test app, tests with WinForms and WPF, a test with Brave, Chrome or Edge, the option of setup, and setup while a program has the DLL loaded |
| `picker.c`, `picker.h`, `ui_picker.c` | Picker arguments, filters, results, subprocess client and the Bare file dialog |
| `ui_settings.c` | The Settings panel (Ctrl+comma), and its search: one hidden pass over the pages collects the rows (`ui_settings_note`) |
| `setfind.c`, `setfind.h` | How well a setting matches the words of the user, with other words for the same thing (`tests/test_setfind.c`) |
| `profiles.c`, `profiles.h` | The profiles: the table of settings, the rules for more than one profile (share, or the first in `profile_order`), own values, go back, the order of Home (`tests/test_profiles.c`, `docs/plans/m24-profiles.md`) |
| `ui_profiles.c`, `ui_profiles.h` | The profiles in the app: read and write of the settings, `:profile`, Undo, the first start, the block Tools of Home |
| `ui_setup.c` | The panel of the first start and Settings > Profiles, with the model of the window |
| `ui_settings.h`, `ui_about.c`, `ui_about.h` | The parts that the pages of Settings share, and the page About with the updates in the app: the daily check, the install at quit (`docs/notes/about-wording.md`) |
| `update.c`, `update.h` | The updates from GitHub: versions, the list of releases, `SHA256SUMS`, one worker for the check and the download (`tests/test_update.c`, `tools/test_update.py` with a local server) |
| `ui_history.c` | The Clear history sheet |
| `util.c` | Strings, UTF-16 and UTF-8, paths, sizes and dates |
| `words.h` | The words of the UI that are different on each system (Recycle Bin or Trash, shortcut or link), examples of paths |
| `json.c` | A small JSON reader |
| `tools/list_text.ps1` | Lists the text that a user reads (string literals of the UI files and the installer), for `docs/notes/product-voice.md` |
| `tools/check_text.cmake` | The `check_text` build check: forbidden words and forms in string literals and in the installer text |
| `cmake/source_paths.cmake`, `tests/test_source_paths.c` | No program holds a folder of the computer that built it: the compiler and cargo flags, and the test that reads the programs |
| `tools/version_syso/`, `cmake/ravager_build.cmake` | The version data of `ravager.exe`, and its build from a copy of the source |
| `.github/workflows/`, `.github/actions/setup/`, `.github/pins.env`, `.github/dependabot.yml` | The GitHub workflows (build, checks, release, version bump), their common setup, and the exact commits of Bare and Ravager (`docs/notes/ci.md`) |
| `tools/version.py` | The version `<major>.<minor>.<bump>` in `CMakeLists.txt`: show, next, check, set |
| `tools/ci/run_tests.py`, `tools/ci/tests.json` | Runs `ctest` on a runner, and the one list of the tests that do not run there (all disk tests), with reasons |
| `tests/bench_open.c` | Measures starts of Conqueror and other programs until the window is complete, cold or warm (`BENCH_KEEP`), with pictures (`BENCH_TRACE`). It can't time Liquid, which hides from captures at the start |
| `tests/bench_engine.c` | Measures one copy, delete, extract or name search, for a comparison with another program |
| `tools/measure_memory.py` | Measures the memory of the app at rest for each look, also of the graphics card, and what it is (`docs/notes/memory.md`) |
| `tools/measure_start.ps1` | Measures the start of the app some times, and names the slowest phases (`mark` in `main.c`) |
| `tools/ci/check_setup.ps1`, `release_notes.py`, `test_tools.py` (in `tools/ci/`) | The check of a setup program on a runner, the text of a draft release, and the tests of these tools |
| `tools/make_icon.py`, `res/brand*.png` | Makes the app icons, and the picture of the app name in the sidebar (in Git, so each checkout has it) |
| `app.rc`, `version.rc.in` | The manifest, icons and images of the app, and the version data template for each C program (`conqueror_version_info` in `CMakeLists.txt`) |

### Folders, tabs and state

| File | Job |
|---|---|
| `fs.c` | Folder listings and searches on worker threads, sort keys, change watches |
| `tabs.c` | A tab: location, history, listing, filter, search, sort, Group by order and selection (by file ID). A restored tab reads its folder when it shows (`tab_wake`) |
| `session.c` | The open and closed tabs, saved so a restart continues |
| `views.c` | Saved folder views: sort, layout, Group by, column widths |
| `viewrule.c`, `viewrule.h` | The view that matches the content of a folder: counts, limits, time (`tests/test_viewrule.c`). `views.c` uses it |
| `pins.c` | The pinned folders of the sidebar |
| `history.c` | Recent folders, searches and commands |
| `db.c` | All saved state in SQLite, and the state folder (`db_state_dir`) |
| `shell.c` | File and folder picker routing, shell icons and type names (also from the last run: `types.cache`), known folders, drives, theme settings |
| `shell_recent.c` | Recent files from the Windows Recent folder or the desktop list of Linux, for Home |
| `shell_menu.c` | The Windows shell context menu ("Show more options") and its verbs |
| `icons.c`, `icons_table.h`, `ui_icons.c` | Conqueror's folder icons (`res/icons.pack`) and the Change icon sheet |
| `watch.c` | Watch history of videos (by volume and file ID), and the videos that Home shows (`watch_unfinished`) |
| `recheck.c`, `recheck.h` | A worker that finds the files of saved videos again, so a drive that is away never blocks a frame (`tests/test_watch.c`) |
| `workspace.c`, `ui_workspace.c` | Workspaces: saved sets of tabs, the split view and the panes, and the Workspaces sheet |
| `portable.c` | Portable mode: the marker file, the data folder and the environment for the helpers |

### Address bar and commands

| File | Job |
|---|---|
| `addr.c` | Classifies what was typed: path, command, program, protocol; suggestions |
| `cmd.c` | The command registry, parser, completion and placeholders. It runs nothing |
| `ui_commands.c` | The table of all commands and the code that runs them (`ui_cmd`) |
| `command_icons.h` | Shared icon constants for the command table and the Windows UI |
| `ui_cmdline.c` | The `:` dropdown, Ctrl+R history and the review sheet for several commands |
| `ui_progline.c` | Completion for a program line in the address bar |
| `cliargs.c` | Options and subcommands from a help text |
| `ui_palette.c` | The command palette (Ctrl+K) |

### Search

| File | Job |
|---|---|
| `query.c` | Query parse, filters, wildcards, regular expressions and ranking |
| `search_roots.c` | The search scopes: selected folders, and the drives of This PC |
| `catalog.c` | The search index for a root (read on the search worker) |
| `docsearch.c`, `docsearch.h` | The documents of a content search: helpers, time limits, one `rg` on a pipe (`tests/test_docsearch.c`, `cmake/docsearch.cmake`, `docs/plans/m23-document-search.md`) |
| `doccache.c`, `doccache.h` | The cache of document text (`doctext.db`): size limit, prune, clear |
| `doc_text.c`, `doc_text.h` | In `ConquerorDoc.exe`: the text of Office and OpenDocument files, and the protocol of the text mode |
| `rgline.c`, `rgline.h` | Reads the lines of `rg --json` (for `fs.c` and `docsearch.c`) |
| `tools/make_documents_fixture.py` | Makes about 1,000 documents to measure the search |

### File operations and clipboard

| File | Job |
|---|---|
| `ops.c`, `ui_ops.c` | Name checks, New folder, Rename, Delete (IFileOperation), with sheets and toasts |
| `ui_transfer.c` | Cut, Copy, Paste, the conflict sheet and the transfer panel |
| `fastcopy.c`, `fastcopy.h` | The fast copy engine: new files on local drives, with several threads. The shell engine does all other items (`tests/test_fastcopy.c`, `tests/bench_copy.c`, `docs/plans/m29-fast-copy.md`) |
| `fastdelete.c`, `fastdelete.h` | The fast engine of a permanent delete: local items, several threads, never into a link. The shell engine does what it leaves (`tests/test_ops.c`) |
| `xferstat.c`, `xferstat.h` | The model of the detailed transfer view: speed, average, time left, the points of the graph (`tests/test_xferstat.c`) |
| `ui_xfer_detail.c`, `ui_xfer_detail.h` | The head and the details of a card in the transfer panel, for `ui_transfer.c` and `ui_instant.c`: bar, graph, figures, the files that go now |
| `instant.c`, `instant.h` | The engine of instant files: scan, job files, order of the work, resume and stop (`tests/test_instant.c`, `docs/plans/m22-instant-files.md`) |
| `ui_instant.c` | Instant files in the app: the start from a paste, the cards in the transfer panel, the figures for their details, the end of a job, the guards for delete and eject |
| `seeds.c`, `seeds.h` | Seeds (files without their bytes): the catalogue `seeds.db` with sources, jobs, log and settings (`tests/test_seeds.c`, `docs/plans/m27-seeds.md`) |
| `seedsrc.c`, `seedsrc.h`, `cmake/zip.cmake` | The sources of a seed: read and compare a copy, an item of an archive or a link. miniz for ZIP streams |
| `seedfind.c`, `seedfind.h` | Finds sources for files: near the file, on all drives, and the saved download address |
| `seedserve.c`, `seedserve.h`, `seed_helper.c` | The helper `ConquerorSeeds`: jobs, bytes for programs, repairs, guards of the sources, "shrink again" |
| `seedpack.c`, `seedpack.h` | The seed packet `.cqseeds`: write, read and check |
| `seedview.c`, `seedview.h` | The model of the window: a copy of the catalogue, the marks, which seeds need an item, new jobs |
| `ui_seeds.c`, `ui_seeds.h` | The Seeds view, the marks in the list, the commands, the panel, the guards for sources, Undo of a delete, the play from a copy |
| `ui_seeds_sheet.c` | The sheets: Shrink to seed, the question before a source goes, Plant |
| `tools/test_seeds.py` | Kills the helper of seeds while programs read, with archives and a faulty local server; `--full` for a full disk |
| `tools/test_instant.py` | Kills the helper of instant files, removes drives, fills a disk and measures |
| `clip.c`, `clipboard_files.c` | Files on the clipboard, and virtual files (for example e-mail attachments) |
| `ui_dnd.c` | Drag and drop as in Explorer |
| `rename.c`, `ui_rename.c` | Bulk rename (F2 with more than one item) |
| `elevate.c` | The command line of `ConquerorAdmin.exe` |
| `recover.c` | The Recycle Bin list, previous versions and the cloud state |
| `ui_safety.c` | The Recycle Bin view, Previous versions, the "in use" and "Try as administrator" sheet, cloud marks |

### Disks (the plans are `docs/plans/m23-disk-manager.md` and `docs/plans/m24-disk-suite.md`)

| File | Job |
|---|---|
| `disks.c`, `disks.h` | The model of the Disks view: the bar, what a user can do (`disk_can`), the layout after a change, the request JSON (`tests/test_disks.c`) |
| `disks_release.h` | The list of the disk reads, and the refusal of all changes in a build with `CONQUEROR_DISK_WRITES=OFF` (`tests/test_disks_release.c`) |
| `disks_job.c` | One disk job on a worker (plan, apply, stop, health), and the journal of an interrupted job (`docs/notes/disks-protocol.md`, `tests/test_disks_job.c` with the fake engine `tests/disks_stub.c`) |
| `ui_disks.c` | The Disks view (through `ui_tools_*`), the menu, the sheets of each change (Choose, Plan, Confirm, Run), the health sheet, the banner of an interrupted job. The words are in `docs/notes/m23-disks-wording.md` |
| `ui_disks_int.h` | What the files of the Disks view share |
| `ui_disks_guide.c` | The guides on the page Tools (new SSD, failing disk, full C:, practice on a virtual disk, sale of the PC): `guides[]`, the sheet with its steps, `:disks guide` |
| `ui_disks_edit.c` | The group Change on the page Tools: partition values, serial number, FAT32, a new layout, no partitions. It draws what the user chooses; the sheet and its steps are in `ui_clone.c` |
| `ui_disks_care.c`, `plat/win/disks_care.c` | The group Care on the page Tools: TRIM, offline and read-only, a drive in a folder, noise and power, the motor, defragmentation, the write cache, the space that Windows keeps, compression of a folder, Dev Drive. The second file does the work with rights in `ConquerorAdmin.exe` (request `care`) On Linux, `disk/src/write/care.rs` does it |
| `ui_disks_bitlocker.c`, `plat/win/disks_bitlocker.c` | The sheet BitLocker (unlock, lock, on, off, pause, recovery key), and its work with WMI in `ConquerorAdmin.exe` (request `care`, `do` "bitlocker") |
| `ui_disks_luks.c`, `plat/plat_crypt.h`, `plat/linux/disks_crypt.c` | Linux: the sheet Encryption (unlock and lock of LUKS and BitLocker, new LUKS password) and its work through UDisks2 as the user. LUKS2 is made by the format of `disks_session.c` |
| `ui_disks_fix.c` | "Repair damage" on the page Tools: what the user repairs from the copies on the same disk, a lost partition back into the table, and "Take back a repair". The sheet and its steps are in `ui_clone.c` |
| `ui_disks_media.c` | The group "Erase and start" on the page Tools: an erase with its certificate, and a stick that starts a PC. It draws what the user chooses; the sheet and its steps are in `ui_clone.c` |
| `disk_found.c`, `disk_found.h` | The model of the recovery: the list of found files (filter, order, marks), lost partitions, the request and the end of a rescue (`tests/test_disk_found.c`) |
| `pc_start.c`, `pc_start.h`, `ui_disks_start.c` | "How this PC starts": the start entries of UEFI (order, start once, on and off, name, add, remove, restore) and new start files for a Windows (`tests/test_pc_start.c`), and its sheet |
| `ui_disks_bootmenu.c`, `disk/src/write/rescue_menu.rs` | "Rescue system on this PC" (`:disks rescuemenu`): the system of a rescue stick on the partition CQRESCUE, its start entry and the removal (`disk/tests/write_rescue_menu.rs`) |
| `disk_multi.c`, `disk_multi.h`, `ui_disks_multi.c` | A stick with several systems (`:disks multistick`) and Windows on a USB disk (`:disks winusb`): the model (`tests/test_disk_write.c`) and what the user chooses. The sheet and its steps are in `ui_clone.c` |
| `disk/src/write/multi.rs`, `win_usb.rs`, `win_usb_sys.rs`, `disk/src/media/grub.rs` | The writes for both (`disk/tests/write_multi.rs`, `write_win_usb.rs`), and the reader of a signed GRUB and shim |
| `disk_newpc.c`, `disk_newpc.h`, `ui_disks_newpc.c` | "Windows for a new PC" (`:disks newpc`): the standard disk drivers of a restored Windows start on other hardware (`tests/test_disk_newpc.c`), and its sheet |
| `disk/src/hive.rs`, `disk/src/write/newpc.rs`, `newpc_logs.rs` | A strict reader and editor of a registry hive, the change of the Windows for other hardware, and the logs of the hive (`disk/tests/newpc.rs`, `review_newpc.rs`) |
| `wipe.c`, `wipe.h`, `ui_disks_wipe.c` | The erase of files and of free space (`ConquerorDisk copy`): the request, the plan, the end (`tests/test_wipe.c`), and its sheet |
| `ui_disks_recover.c` | The group "Recover" on the page Tools: the rescue of a damaged disk with its map and card, and the search for lost partitions and files with a preview |
| `disks_queue.c`, `disks_queue.h`, `ui_disks_list.c` | The list of planned changes of a disk: the states, the order, the check of the real disk before each change; its sheet and its run (`tests/test_disks_queue.c`) |
| `ui_disks_tools.c` | The page Tools: the table of the tools (`tools[]`), the sheet of a tool, the maps, the hex view, the document in a sheet, save and copy |
| `ui_disks_health.c` | The page Health: values, graphs over time, the life of an SSD |
| `ui_disks_saved.c` | A copy of the partition table before each change, in the folder `tables` of the state folder |
| `ui_disks_watch.c` | The disks in the background: the history, and the messages about a new disk, a full drive and worse health |
| `disks_sess.c`, `disks_sess.h` | One session with a disk program over pipes: lines, end, exit code |
| `disks_read.c`, `disks_read.h` | Reads of disks (`disk_read_start`): one session with rights, one without, one for the copies, one for the images and (Linux) one with the disk writer, shared by all reads and changes (`docs/notes/disks-read-protocol.md`, `tests/test_disks_read.c`) |
| `copy_jobs.c`, `copy_jobs.h` | The model of a copy with a check: the request, the jobs, the plan, the end, the texts (`docs/notes/disks-copy-protocol.md`, `tests/test_copy_jobs.c`) |
| `ui_copies.c` | The page Copy: the sheets, the copies in work (also in the transfer panel), the removes of a mirror, hash files |
| `disk_tasks.c`, `disk_tasks.h` | The model of saved backup jobs: the checks, the schedule, the requests, the file `backups.json`, import and export (`tests/test_disk_tasks.c`) |
| `ui_disks_tasks.c` | The page Backup: the jobs, their sheet, the runs by schedule, the list of backups with their files, versions and changes, and the restore |
| `disk_images.c`, `disk_images.h` | The model of images and virtual disks: the request, the formats, the facts, the recent images (`docs/notes/disks-image-protocol.md`, `tests/test_disk_images.c`) |
| `disk_trial.c`, `disk_trial.h` | "Start in a virtual PC" for an image: the calls of VirtualBox, the layer for all writes, the end and the clean-up (`tests/test_disk_trial.c`, a real run with `CONQUEROR_TRIAL_REAL`) |
| `image_remote.c`, `image_remote.h`, `ui_images_remote.c` | An image to and from a remote location in checked parts (`:disks remoteimage`, `tests/test_image_remote.c`) |
| `clone_trial.c`, `clone_trial.h`, `ui_disks_clonetrial.c` | A copied disk starts in a virtual PC from a temporary VHD (`:disks trial`, `tests/test_clone_trial.c`) |
| `shutjobs.c`, `shutjobs.h`, `ui_disks_off.c` | "Back up, then turn off" (`:disks shutdown`): the jobs, the countdown, the hold on the session (`tests/test_shutjobs.c`) |
| `plat/plat_session.h`, `plat/win/session_end.c`, `plat/linux/session_end.c` | The end of the session (off, restart, sign-out) and the hold on it (`tests/test_session_end.c`) |
| `ui_images.c` | The page Images, and the files of a partition (`dk_part_files`): a new image, the partitions and files of an image, check, convert, virtual disks and ISO files |
| `disk_write.c`, `disk_write.h` | The model of a clone, a restore and a comparison: targets, the layout with new sizes, the request, the plan, the end (`tests/test_disk_write.c`) |
| `ui_clone.c` | The sheet of a clone (disk or partition), a restore and a comparison: Choose, Snapshot, Plan, Confirm, Run, End, and its card. The clone of the running Windows disk is in `ui_disks.c` |
| `plat/win/disks_shadow.c` | In `ConquerorAdmin.exe`: shadow copies, so a copy can read files that programs have open |
| `plat/plat_care.h`, `plat/win/care.c`, `plat/win/pack.c`, `plat/linux/care.c` | Care without rights: the kind of a disk, the weekly optimization, the space that Windows keeps, and the compression of a folder with the WOF driver and a check of each file (`tests/test_compress.c`) |
| `disks_doc.c`, `disks_doc.h` | `DiskDoc`: facts and tables from the answers, and their text, HTML and JSON (`tests/test_disks_doc.c`) |
| `disks_hist.c`, `disks_hist.h` | The history of the disks in SQLite, what changed, what became worse, the life of an SSD (`tests/test_disks_hist.c`) |
| `disk/src/` | `ConquerorDisk` (Rust): `serve.rs` and `job.rs` (the protocol), `dev.rs`, `ident.rs` and `sys/` (disks and images), `fs/`, `map.rs` and `boot.rs` (file systems), `table.rs`, `smart/`, `scan.rs`, `speed.rs`, `facts.rs`, `check.rs`, `events.rs`. `copy/` is the copy engine (`ConquerorDisk copy`), which works only through the file system. Its `wipe_files.rs` and `wipe_free.rs` overwrite files and free space (`disk/tests/wipe.rs`). Tests: `disk/tests/` |
| `disk/src/fs/` | The readers of file systems (`mod.rs` has the interface and the detection): NTFS, FAT, exFAT, ext4, and `xfs.rs`, `btrfs.rs` (with `lzo.rs`), `hfsplus.rs`, `apfs.rs` (with `decmpfs.rs`, the walk in `tree.rs`), which only list and copy (`Kind::list_only`). `fs_list` and `fs_extract` of `serve` copy files of a partition. Tests `disk/tests/fs_read.rs`, `fs_unix.rs` (own images only) |
| `disk/src/rescue/` | The rescue of a damaged disk as GNU ddrescue does it, into a raw image (`rescue`, `rescue_info`, `rescue_mark`, `rescue_report` of `serve`): `engine.rs` (phases, hang, pauses), `map.rs` (the map format of ddrescue), `target.rs` (never on the source disk), `plan.rs` (used areas and files first), `saved.rs` (marks, report). `docs/notes/disks-rescue-protocol.md`, tests `disk/tests/rescue.rs` |
| `disk/src/backup/` | File backups with versions (`backup_...` of `ConquerorDisk copy`): `format.rs` (the bytes), `cdc.rs` (the cut into blocks), `store.rs` (files, index, lock), `tree.rs` (folders), `add.rs` and `run.rs` (a new version), `browse.rs`, `restore.rs`, `care.rs` (check, prune, repair). `docs/notes/disks-backup-format.md`, `docs/notes/disks-backup-protocol.md`, tests `disk/tests/backup.rs`, `disk/tests/backup_process.rs` |
| `disk/src/recover/` | Lost partitions and lost files (`find_partitions`, `find_files`, `peek`, `recover_files` of `serve`): `parts.rs` (marks and their proof), `files.rs` (deleted files, their state), `formats.rs` and `carve.rs` (files by type), `save.rs` (the copies on another disk), `volume.rs` and `patch.rs` (a file system from its copies, in memory). `docs/notes/disks-recover-protocol.md`, tests `disk/tests/recover*.rs`, samples `disk/tests/data/formats/` |
| `disk/src/fs/ext4/lost.rs` | Deleted files of ext from the journal and the inode tables |
| `disk/src/image/` | Images and virtual disks (`ConquerorDisk image`, and `image_make` of a disk in `serve`): one file for each format, the pipeline, browse and extract, `source.rs` (shadow copies, locks), `chain.rs` (incremental images, joins), `prune.rs` (which old images go), `diff.rs` (changed files of two images), `protect.rs`. Images of other programs, read only: `vdi.rs`, `ewf.rs` (E01), `clonezilla.rs` with `partclone.rs` and `packed.rs` (gzip, zstd). `docs/notes/disks-image-protocol.md`, tests `disk/tests/image*.rs`, references of `qemu-img` in `disk/tests/data/` |
| `disk/src/write/`, `disk/src/bin/ConquerorDiskWrite.rs` | `ConquerorDiskWrite` (cargo feature `write`): `plan.rs` (identity, checks, layout), `content.rs`, `convert.rs` (a copy to another sector size and the EFI partition of a GPT copy, tests `disk/tests/write_convert.rs`), `exfat_sector.rs` (the boot regions of exFAT for another sector size), `ntfs_fit.rs` (a smaller NTFS), `kinds.rs` (the type of a partition), `run.rs` (the copy), `start.rs` (the start files after new IDs), `tables.rs`, `win.rs`, `linux.rs`. Without a source: `change.rs` (the stages), `edit.rs` (table values, serial numbers), `logical.rs` (a primary partition becomes a logical one and back, tests `disk/tests/write_logical.rs`), `layout.rs` (clear, new layout, format), `mkfat.rs` (FAT32), tests `disk/tests/write_edit.rs`. `erase.rs` (overwrite, test and check of a disk, a partition or the gaps), `purge.rs` (erase commands of NVMe and ATA), `keys.rs` (the key places of BitLocker and LUKS), tests `disk/tests/write_erase.rs`, `write_purge.rs`. Repairs from a copy with an undo file: `repair.rs` (table, GPT, start code `mbr.asm`, `undo`), `repair_fs.rs` (boot sector, MFT, FAT, superblock), tests `disk/tests/write_repair.rs` Start media: `media.rs`, `fatfill.rs` (FAT32 with files), `mkext4.rs`, `pi.rs` (first start of a Raspberry Pi), tests `disk/tests/write_media.rs`. `session.rs` and `linux_host.rs` are the session of Linux, `care.rs` is the care of disks on Linux (`docs/notes/disks-write-protocol.md`, `disk/tests/write*.rs`, `disk/tests/review_write.rs`, `disk/tests/review_stage5.rs`, `disk/tests/review_stage6.rs`, `disk/tests/review_stage8.rs`, `disk/tests/review_stick.rs`, `tools/linux/test_disk_write.py` with real file systems in a container) |
| `disk/src/uefi.rs`, `uefi_sys.rs` | The start entries of UEFI: the pure format of the variables (`Vars`, `Snapshot`, a fake), and the firmware calls of Windows and `efivarfs`. The read `start_entries` |
| `disk/src/write/pc_start.rs`, `start_entries.rs`, `win_start.rs`, `win_pc_start.rs` | How the PC starts: the changes of the start entries with a saved file, and the start files of Windows with bcdboot (`disks-write-protocol.md`, `disk/tests/write_pc_start.rs`) |
| `disk/src/media/` | The reads for start media (`media_info`, `media_check`): `mod.rs` (what a file is, if a disk starts), `stream.rs` (packed images), `wim.rs` and `unpack.rs` (Windows images and their split), `fat.rs`. The reader of UDF is `disk/src/image/udf.rs`. Tests `disk/tests/media.rs`, fixtures `disk/tests/media_common/` |
| `plat/win/disks_reader.c`, `cmake/disk_reader.cmake`, `cmake/disk_reader_hash.cmake` | In `ConquerorAdmin.exe`: the start of `ConquerorDisk.exe` with rights after a check of its SHA-256. The build of the reader |
| `plat/win/disks_writer.c` | In `ConquerorAdmin.exe`: the plans and runs of `ConquerorDiskWrite.exe`: identities, locks, pause, stop, and the growth of NTFS after a clone |
| `plat/plat_vdisk.h`, `plat/win/vdisk.c`, `plat/linux/vdisk.c` | Open and close a virtual disk or an ISO file as a drive |
| `tools/linux/make_disk_images.sh` | Makes disk images with real file systems for `disk/tests/fs_real.rs` (`CONQUEROR_DISK_IMAGES`) |
| `ui_disks_sample.c`, `ui_disks_sample.h` | Made-up disks, reads and a made-up job for captures (`CONQUEROR_DISKS_SAMPLE=normal`, only with `CONQUEROR_DEV_TOOLS`) |
| `plat/win/disks.c` | The read of the disks, partitions and health on Windows without administrator rights (`tests/test_plat_disks.c`) |
| `plat/plat_disks.h` | The reads of the disks and the sessions with the engine |
| `plat/win/disks_session.c` | Conqueror's end of a session: starts `ConquerorAdmin.exe disks <pipe>` and moves the lines |
| `plat/win/disks_admin.c`, `disks_engine.h` | In `ConquerorAdmin.exe`: the session, the plans, the one apply, the lock, the journal folder, the engine processes (`tests/test_disks_admin.c` with `tests/disks_engine_stub.c`) |
| `plat/win/disks_proto.c` | Pure: requests, the identity of a disk, the command lines and events of the engine, the journal, MBR tables |
| `plat/win/disks_native.c` | The writes without the engine: MBR and blank disks, erase, names, letters. Also the disks from a file for the tests |
| `plat/win/disks_users.c` | Who uses a volume, and the release of a volume that a program only watches (Everything), before a job |
| `plat/win/disks_smart.c` | SMART of SATA and USB disks |
| `cmake/disks.cmake`, `cmake/patches/disk-manage/` | The build of the disk engines, and our patches (the first line of each patch tells its subject). `cmake/disks_hashes.cmake` puts the SHA-256 of the engines into `ConquerorAdmin.exe` |
| `tools/check_disks_variables.cmake` | The ctest of a build without developer tools: no variable for a test engine is in the programs |
| `ui_disks_spaces.c`, `plat/win/disks_spaces.c` | Windows: the sheet "Storage pools" (`:disks spaces`), and its work in `ConquerorAdmin.exe` (request `pool`) |
| `ui_disks_iscsi.c`, `plat/win/disks_iscsi.c` | The sheet "Network disks" (`:disks iscsi`), and its Windows work (request `iscsi`). Linux: `disk/src/write/iscsi.rs`, `linux_net.rs` |
| `plat/win/disks_wmi.c`, `disks_wmi.h` | The storage classes of WMI for both, with their thread (`tests/test_disks_wmi.c`, a made-up Windows) |
| `disk/src/write/dynamic.rs` | A dynamic disk becomes a basic one and keeps its files (`:disks basic`, `disk/tests/write_dynamic.rs`) |
| `disk_pools.c`, `disk_pools.h`, `ui_disks_pools.c` | Linux: RAID, volume groups, Btrfs, ZFS and drives in a folder (`:disks volumes`): the model (`tests/test_disk_pools.c`) and the sheet, with its own sample data |
| `disk/src/write/pools/` | Linux: `mod.rs` (plan, apply, members), `md.rs`, `lvm.rs`, `btrfs.rs`, `zfs.rs`, `folder.rs` (fstab), `linux.rs` (programs, mounts, files). `docs/notes/disks-pools-protocol.md`, tests `disk/tests/write_pools.rs` |
| `tools/linux/pools_guest.sh`, `tools/linux/test_pools.py` | The real mdadm, LVM and Btrfs in a qemu guest in a rootless container |
| `tools/test_disk_suite.ps1` | The disk suite with the real programs on virtual disks that it makes: 18 cases, one process each. It needs an administrator; `-DryRun` needs none. It takes its rules from `tools/test_disks.ps1` |
| `tests/test_disk_suite_script.ps1`, `tests/disk_suite_false.ps1` | The ctest `disk_suite_script`: the safety net, a dry run with a false Windows, and each request through the real parsers |
| `tools/test_disks.ps1` | Real writes on virtual disks, or on one named USB disk (`-RealDisk` reads all of it, then erases it). It needs an administrator. `tests/test_disks_script.ps1` tests its safety rules with a false Windows |
| `plat/linux/disks.c`, `disks_lx.h` | Linux: the list from one UDisks2 call or from `/sys/block`, the devices of the running system, health, and the watch for changes |
| `plat/linux/disks_session.c` | Linux: the engine: plans with checks, the identity check before each write, the UDisks2 calls, and the start of `ConquerorAdmin disks` |
| `plat/linux/disks_admin.c` | Linux: clone, backup and restore as root with `partclone`, after a check of the open device |
| `tests/posix/test_linux_disks.c`, `tools/linux/test_disks.sh`, `disks_guest.sh`, `test_disks_admin.py` | A small UDisks2 on a private bus; the real UDisks2 with loop devices; the same in a qemu guest without root on the PC; wrong jobs for `ConquerorAdmin disks` |

### Archives and sizes

| File | Job |
|---|---|
| `arc.c` | The host side of archive jobs (pipes to `ConquerorArc.exe`) |
| `arc/engine.c`, `arc/journal.c`, `arc/worker.c` | The archive engine, its recovery journal and the worker process |
| `plat/win/arc7/adapter.cpp` | The COM interfaces of `7z.dll` behind `arc/arc7.h` |
| `arcpath.c` | Safety checks of paths in an archive |
| `arctools.c`, `arctools.h` | Wildcard masks, CRC-32, format capability table, safe ZIP comments & repair, split/combine files, session password vault (`tests/test_arctools.c`) |
| `arcview.c`, `ui_arc.c` | Archives as folders, the Extract bar, right-click archive actions, and full WinRAR/7-Zip archive sheets |
| `dirsize.c` | The recursive folder size scanner |
| `sizes.c`, `ui_sizes.c` | Folder sizes in the list, and their settings |
| `storehist.c`, `storehist.h` | The model of the storage graph: points, the estimate from file dates, periods, jumps, forecast, CSV (`tests/test_storehist.c`, `docs/plans/m25-storage-graph.md`) |
| `storescan.c`, `storescan.h` | The workers of the storage graph: the scan by date, samples of the drives, saved points, watch, limits and notes (`tests/test_storescan.c`) |
| `ui_storage.c`, `ui_storage.h`, `ui_storage_int.h` | The strip of the storage graph, the drop-down Git or Storage, its menus, the `:storage` commands and the hover card |
| `ui_storage_big.c` | The large view of the storage graph: forms, figures, log and lists, periods, notes, limit, export |
| `ui_storage_draw.c`, `ui_storage_draw.h`, `shaders/storage.glsl` | The shapes of the storage graph (the shader is in the header of the timeline shaders) |
| `diskmap.c` | The squarified treemap layout |
| `treecache.c`, `treecache.h` | Smart Tree view cache: immutable ref-counted snapshots, `.ctree` disk cache, live `PlatWatch` incremental subtree updates and offline reconciliation (`tests/test_treecache.c`) |
| `cleanmap.c`, `cleanmap.h` | The space to clean below each folder, for the marks on the Tree map (`tests/test_cleanmap.c`) |
| `clean.c`, `clean.h` | The model of the Clean screen (Ravager JSON lines, rows, marks, the levels and the view (`CleanView`: level, filter, sort, headings), the list for `clean --from`, results) and `CleanRun`: the runs of `ravager.exe` on a worker, stop, quit, `RAVAGER_DATA_DIR` (`tests/test_clean.c`, `tests/test_clean_run.c` with the fake program `tests/clean_stub.c`). `cmake/ravager.cmake` builds `ravager.exe` |
| `ui_clean.c` | The Clean screen: the run object, the Undo record of a clean (`ui_undo_recycle_then`), feedback jobs, the rule clean (`ui_clean_safe` with a level), the history; the screen (`:clean`, through `ui_tools_*`): the level bar, search, sort, Group by, the menus, the Why sheet, the time left, the sheets for a full bin and for apps in use, the sheets and keys |
| `games.c`, `games.h` | Games: the list, order, totals, the parsers of the launcher files, the choice of a program in a folder, known mods and save folders (`tests/test_games.c`) |
| `games_scan.c`, `games_scan.h` | The worker that finds games: registry, manifests, the Galaxy database, game folders and what the user added |
| `games_online.c`, `games_online.h` | Covers and details of games from the Steam store, with a cache (`tests/test_games_online.c`) |
| `games_play.c`, `games_play.h` | Counts the play time of a game that Conqueror started |
| `ui_games.c` | The Games view (through `ui_tools_*`), its menu and actions, the sheet to add or edit a game, the Home block. `tools/make_games_fixture.ps1` makes games for `CONQUEROR_GAMES_ROOT` |

### Media and player

| File | Job |
|---|---|
| `media.c` | Video lengths, with a cache |
| `library.c`, `library.h` | The media library: its folders, the scan worker, the cache `library.cache` and the watches (`tests/test_library.c`) |
| `libgroup.c`, `libgroup.h` | The items of the library and their groups: films, series with seasons, artists with albums |
| `libname.c`, `libname.h` | The parser of film, episode and song names, and the key that decides if two names are the same (`tests/test_libname.c`) |
| `doc_preview.c`, `doc_preview.h` | Preview process, pipe replies and the selected page or excerpt (preview pane, and Quick look without a preview handler) |
| `doc_worker.c` | Reads the selected document, extracts Office and OpenDocument text and requests PDF page one |
| `photo.c`, `photo.h` | Rating, dimensions and date taken of photos, videos and songs: worker threads, the cache `photo_cache` (`tests/test_photo.c`) |
| `jpeghead.c`, `jpeghead.h` | The same values from the header of a JPEG file, about 20 times faster than Windows (`tests/test_jpeghead.c`) |
| `posters.c` | Video posters when Windows and Bare cannot make a thumbnail |
| `covers.c` | Cover art for songs: online search, pictures next to songs, covers that the user chose (cache) |
| `player.c` | mpv or the VLC helper, followed over JSON IPC (resume points) |
| `ui_getplayer.c` | The sheet when Play finds no player (winget) |
| `play/play.c`, `play/ui.c` | `ConquerorPlayer.exe` and its controls |
| `play/mpvlib.c`, `play/opts.c`, `play/thumbs.c` | libmpv load, mpv options and seek thumbnails |
| `play/picture.c` | Linux: the thread that takes the picture of libmpv from memory, for one window |
| `play/vis*.c`, `play/shaders/` | The audio visualiser (analysis, sample feed, styles, options) |

### Quick look, tags and power tools

| File | Job |
|---|---|
| `quick.c`, `ui_quick.c` | Quick look, the metadata editor, the write job of `:meta` and `:rate` with its Undo, and the batch image convert |
| `tags.c`, `ui_tags.c` | Tags, colour labels, the folder filter and smart folders |
| `compare.c`, `dupes.c`, `ui_tools.c` | Compare and sync of folders, duplicate files, and the tool views, including the Tree view body (`ui_tools_map_body`) over `treecache.c` (open files, preview link, high-contrast tiles, Git and tag status dots/columns, zoom, filters and ranked files inside `ui_main`) |
| `git.c`, `ui_git.c` | Git status worker, paged history, folder totals, process input and output, Git column and branch in the address bar |
| `gitlog.c` | Log and tree parsers, graph lanes, diff line pairs, author colours, time scale, date labels, lens, hit test and axis motion (`tests/test_gitlog.c`) |
| `ui_timeline.c`, `shaders/timeline*.glsl` | Git strip, lens, peek card, graph, menu, `:timeline`, search, file history, Git tools, local drafts, edit review, temporary tabs and Back to latest |
| `ui_gitdiff.c` | Commit comparisons, visible file rows, unified, split and word diffs, read-only snapshots, path search, image previews and media playback via `git_query` |
| `gitedit.c` | Commit previews, history replay, line staging, merge results, repository management, hosting, Undo and Redo, recovery refs and historical copies (`tests/test_gitedit.c`) |
| `tools/make_orientation_fixture.py` | Makes JPEG photos with each EXIF orientation. `bare_picture` in Bare turns them (`src/orient.h`, `src/picture.c`) |
| `tools/make_git_fixture.ps1` | Makes a disposable Git repository under %TEMP% (authors, merge, tags, upstream, uncommitted changes; `-Commits`) |
| `term.c`, `ui_term.c` | The terminal model and the terminal pane (ConPTY) |
| `hashes.c`, `ui_hashes.c` | File hashes on a worker, and the Hashes sheet |
| `persona.c`, `persona_scan.c` | "What you are": counts of names and commits, the network, the reasons (`tests/test_persona.c`), and the disk scan worker |
| `persona_table.h`, `persona_weights.h` | Generated tables and weights of the network. Do not edit: see `docs/notes/persona.md` |
| `ui_persona.c` | The "What you are" item of the status line (Liquid: the header trail), its sheet and settings |
| `tools/persona/` | `spec.py` (titles, groups, words), `dataset.py` (training profiles), `train.py` (training, C headers) |
| `ui_details.c` | The Details pane (Alt+Shift+P): properties of the selection, in the place of the preview pane |
| `explorerkeep.c`, `explorerkeep.h` | The rules of the memory keeper of File Explorer: safe time, limit, the log `explorer.csv` (`tests/test_explorerkeep.c`, `docs/plans/m26-explorer-relief.md`) |
| `plat/plat_explorer.h`, `plat/win/explorer.c` | The process of the taskbar: its memory, what it does now, a restart. `fm_helper.c` has the timer and the notifications |
| `ui_fm.c` | The default file manager setting (Conqueror side), the block File Explorer of Settings, and the "Show in folder" item that the launcher posts |
| `goz.c` | The goz pipe client (see `docs/notes/goz.md`) |

### Code editor (`ed/` and `ui_coder*.c`)

| File | Job |
|---|---|
| `ed/edfile.c`, `ed/edtext.c` | File type, the load thread, the safe save, the text codecs and line endings |
| `ed/edsyntax.c`, `ed/queries/` | Tree-sitter languages, parse, colour spans and symbols |
| `ed/edsearch.c`, `ui_coder_find.c` | PCRE2 search and replace in folders, and its panel |
| `ed/eddiff.c` | The line diff |
| `ed/edmarks.c` | The changed lines of a document against its last commit (`tests/test_edmarks.c`). `BareEditor.marks` in Bare draws them |
| `ed/edhex.c`, `ui_hex.c` | The hex view |
| `ed/edbig.c`, `ui_bigtext.c` | The large-file view (files over 16 MB) |
| `ed/edwatch.c` | Watches the open files for changes on disk |
| `ui_coder.c` | The editor workspace and its open documents |

### Automation

| File | Job |
|---|---|
| `rules.c` | The rule model (YAML through libyaml) |
| `rules_engine.c` | Triggers, conditions and actions of rules |
| `script.c` | The Lua runtime for rules |
| `ui_rules.c` | Rule runs, the dry run sheet and the Rules sheet (also the runs of plugin commands), and the weekly clean rule file (`ui_rules_new_clean`) |
| `plugins.c`, `ui_plugins.c` | Plugins: manifest, digest, signature and trust; their commands, columns, previews, sidebar and review sheet |
| `tools/make_media_fixture.py` | Makes a disposable folder of films, series and music, and a watch history for captures (`--history <state folder>`) |
| `tools/test_stale_list.py` | Runs the app on a hidden desktop: Home after a folder with groups, and `:tab close` in Liquid. Gives the address of a crash |
| `tools/test_workflows.py` | Usual tasks and failures in the real app on a hidden desktop: names, rename, delete, copy, killed copies and moves, damaged state, missing helpers, all screens in three looks, a full bin, apps in use and a real clean |
| `tools/test_tab_drag.py` | Drags a file to a tab on a hidden desktop with played input: the tab must open. `BARE_EVENTS` gives file drags their pointer |
| `tools/test_picker.ps1` | Exercises file picker modes, prompts and return values in a disposable directory |
| `tools/sign_plugin.ps1` | Makes a signing key and signs a plugin (`plugin.sig`) |

### Remote, network and downloads

| File | Job |
|---|---|
| `remote.c` | The client of `ConquerorRemote.exe` (`docs/notes/remote-protocol.md`) |
| `rpath.c` | Remote locations as paths |
| `remoteview.c`, `ui_remote.c` | Remote folders in tabs, and the sign-in and host key sheets |
| `ui_net.c` | The Conqueror network sheets |
| `ui_download.c` | The download manager UI |
| `remote/src/backend/` | SFTP, FTP, WebDAV, S3, ADB, MTP and local backends |
| `remote/src/net/` | The network: identity, peers, shares, sync, wire format |
| `remote/src/dl/` | aria2 and yt-dlp downloads |
| `remote/src/proto.rs`, `server.rs`, `win.rs` | The pipe protocol, the server loop and the `unsafe` Windows code (`win_net.rs`: the network adapters) |
| `remote/src/netboot/`, `netboot_view.c`, `netboot_view.h`, `ui_disks_netboot.c` | Start over the network (`:disks netboot`): `mod.rs` (servers, PC list, code), `dhcp.rs`, `tftp.rs`, `http.rs`, `fat.rs` (reads the rescue image); the model and the sheet (`docs/notes/netboot-protocol.md`, `tests/test_netboot.c`). The rescue side is in `packaging/rescue/rootfs` (`rescue-net`, `rescue-netimage`) |
| `remote/build.rs` | The version data of `ConquerorRemote.exe`, from `src/version.rc.in` (ctest `remote_version`, `tests/test_remote_version.ps1`) |
| `remote/src/unix.rs` | `win.rs` for Linux: the socket, the keyring (Secret Service), the clipboard, mDNS, folders and processes |

### Context engine (`context/`, Rust)

The design is `docs/plans/m19-context-engine.md`. The prior art is `docs/notes/context-prior-art.md`. Test with
`cargo test --release --locked` in `context/` (ctest name `context_rust`).

| File | Job |
|---|---|
| `context/src/main.rs` | The command line: `profile <path>... [--json] [--redact] [--top] [--prices] [--each] [--min-calls]`, `version` |
| `context/src/each.rs` | `--each`: one row for each path (cost shares by source), and the 15% rule for Read results |
| `context/src/prefix.rs` | Prefix report: prefix size by thread kind, and its parts (system prompt, tool definitions by server, first messages) |
| `context/src/roundtrip.rs`, `context/src/readonly.rs` | Round-trip report: runs of read-only calls, and the list of read-only programs |
| `context/src/sim.rs` | Compaction simulation: estimated cost for fixed compaction limits |
| `context/src/reader.rs` | Reads Claude Code transcripts (JSONL): threads, calls with one count for each `message.id`, tool results as sizes and hashes |
| `context/src/analysis.rs` | Token and cost totals, context sizes, the JSON report and the text summary |
| `context/src/calib.rs` | Token estimate for tool results from usage deltas (fit and test error) |
| `context/src/carry.rs` | Cost by source: first cost, carry in later calls, check against the measured cache reads |
| `context/src/detect.rs` | The detectors (duplicate and overlapping reads, cache rewrites, large results and others) |
| `context/src/prices.rs`, `context/prices.json` | The dated list-price table and the cost of a call |
| `context/src/pictures.rs` | The size of an image in a tool result, and its tokens |
| `context/src/util.rs` | Hash, percentiles, time parse, path redaction |
| `context/tests/profiler.rs` | Tests with traces that the test code makes |

### Video editor (`vedit/` and `ui_vedit*.c`)

| File | Job |
|---|---|
| `vedit/edl.c` | The edit list (pure) |
| `vedit/probe.c`, `vedit/keys.c`, `vedit/parse.c` | ffprobe data, the keyframe index and the text parsers |
| `vedit/plan.c`, `vedit/enc.c` | The plan of ffmpeg runs and the encoder choice |
| `vedit/run.c`, `vedit/export.c`, `vedit/journal.c` | ffmpeg runs, the export and its recovery journal |
| `ui_vedit.c`, `ui_vedit_preview.c`, `ui_vedit_export.c` | The workspace, the preview (hidden mpv) and the export queue |

### Platform layer (`plat/`)

All Win32, COM and Shell code. Each `plat/plat_<area>.h` has its Windows code in `plat/win/<area>.c`.
`plat/plat.h` includes all of them. See `docs/notes/platform-layer.md`.

| Area | Job |
|---|---|
| `base`, `sync`, `time`, `text` | Errors, threads and locks, clocks, text conversion and sort keys |
| `file`, `fsinfo`, `watch`, `paths` | Files, file IDs, fast folder reads, change watches, known folders |
| `fileop`, `shell`, `shell_menu` | IFileOperation, shell icons and names, file dialogs, modal picker wait and output, the shell context menu |
| `clip`, `dnd` | The clipboard and OLE drag and drop |
| `launch`, `proc`, `worker`, `pty` | Open items, processes and the registry, helper processes, ConPTY |
| `instant` | Files that a folder shows before their bytes are there: Cloud Files API (`win/instant.c`), FUSE (`linux/instant.c`, `posix/file_at.c`, `tests/posix/test_instant_fs.c`) |
| `seed` | Seeds: remove the bytes of a file, and give them again when a program opens it (`win/seed.c` Cloud Files, `linux/seed.c` FUSE, `tests/test_seed_sys.c`) |
| `win/cloud.c`, `win/cloud.h` | The Cloud Files code that instant files and seeds share |
| `copy` | The calls of the fast copy engine: `CopyFile2`, disk types, and the notes that remove blank files after a killed copy (`win/copy.c`). `posix/copy.c` is empty |
| `link` | Shortcut files (.lnk) that Create shortcut, Paste shortcut and an Alt drop make |
| `pipe_client`, `player_ipc`, `player_window` | Named pipes, the player pipe and the player windows |
| `plat_doc_pdf.h`, `win/apps/doc_pdf.c` | PDFium in the document helper: the picture of page one, and the text of all pages |
| `media`, `quick`, `hash`, `http` | Media properties, the values of a photo (`win/photo.c`, `linux/photo.c`), preview handlers and codecs, BCrypt hashes and P-256 signatures, WinHTTP |
| `spare` | A hidden process that is ready for the next start: `main.c` hands its command line to it (`win/spare.c`, `posix/spare.c` is empty) |
| `safety`, `fm`, `hotkey` | Restart Manager, Recycle Bin, shadow copies, default file manager, hotkeys |
| `ui`, `window` | UI requests outside the window, the window place on the screen, the hide of the window at quit |

### Linux version

Each area of `plat/` has its Linux code in `plat/posix/`, `plat/linux/` or `plat/sdl/`. The state is in `docs/notes/linux-log.md`.

| File | Job |
|---|---|
| `cmake/linux.cmake`, `cmake/linux_plat.cmake`, `cmake/linux_flags.cmake`, `cmake/linux_tests.cmake` | The Linux programs, libraries, flags and tests |
| `cmake/linux_archives.cmake`, `plat/posix/arc7_posix.h`, `tests/posix/test_arclinks.c` | `7z.so`, `ConquerorArc`, and links and permissions in archives (`arc/engine.c`) |
| `cmake/linux_tools.cmake` | `ConquerorDoc` with PDFium, and `ravager` |
| `cmake/linux_rust.cmake`, `tools/linux/rust_notices.py` | `ConquerorRemote` and `ConquerorDisk` with cargo, its tests and the licenses of its crates |
| `tests/posix/test_servers.c`, `tools/linux/servers/`, `tools/linux/test_desktop.sh` | Remote locations against real servers in containers; the keyring, the clipboard and mDNS (by hand) |
| `plat/plat_compat.h`, `plat/posix/compat.c` | The Microsoft C functions and the wide printf for Linux |
| `plat/posix/` | Code for all POSIX systems: files, text, sync, time, processes, PTY, copy and move, pipes, hashes, signatures |
| `plat/linux/system.c`, `volumes.c`, `known.c` | Futex, mounts, drives, volume labels and known folders |
| `plat/linux/watch.c`, `trash.c`, `safety.c`, `http.c` | inotify, the trash, users of a file and pkexec, libcurl |
| `plat/linux/fusefs.c`, `fusefs.h` | The FUSE mount that instant files and seeds share (`fusermount3`, sizes of the protocol) |
| `plat/linux/desktop.c`, `shell.c`, `shell_menu.c`, `launch.c`, `link.c` | MIME types and applications, type names, eject, open, links |
| `plat/linux/apps.c`, `ui_props.c`, `ui_props.h` | Properties with permissions, and Open with (Linux only) |
| `plat/plat_font.h`, `plat/linux/font.c`, `plat/win/font.c` | Installed fonts and the icon font of Linux |
| `tools/linux/make_icon_font.py`, `res/icons-linux.ttf` | The icon font from Fluent UI System Icons. A new icon needs a row in the script |
| `plat/linux/image.c`, `typeicon.c`, `appdata.c` | Pictures, own type icons and the data in the program |
| `plat/linux/media.c`, `quick.c`, `hotkey.c`, `fm.c` | Media lengths, sound, EXIF and tags, hotkeys, default file manager |
| `plat/sdl/clip.c`, `dnd.c`, `window.c` | Clipboard, drops and the window, through SDL3 |
| `plat/sdl/drag_x11.c`, `drag_wayland.c` | Drags out of the window (files and tabs) in X11 (XDND) and Wayland |
| `plat/sdl/player_window.c` | The window, keys and wheel of the player for libmpv |
| `tools/linux/test_drag.sh`, `x11_session.sh`, `kwin_session.sh`, `kwin_input.c`, `kwin_shot.py` | A drag test, and the X11 and Wayland sessions without a screen for tests |
| `plat/linux/apps/open_helper.c`, `tools/linux/test_open.sh` | `ConquerorOpen` for Linux: folders and "Show in folder" of other programs (D-Bus `org.freedesktop.FileManager1`), and its test |
| `plat/linux/fm.c` | The setting for folders on Linux (`mimeapps.list`, the D-Bus file), and the sockets that find a window for "Show in folder" |
| `plat/linux/look.c`, `dbus.c`, `tools/linux/test_look.sh` | The look of the desktop (dark, accent, contrast, motion) from the portal or `gsettings`, libdbus at run time (both buses, a reader for all values), and a test |
| `plat/linux/recent.c` | The files that programs opened lately (`recently-used.xbel`), for Home |
| `plat/linux/apps/admin_helper.c` | `ConquerorAdmin` for Linux, which `pkexec` starts |
| `tests/posix/`, `tools/linux/test_source.py` | The Win32 calls of the test fixtures, `test_linux.c`, `test_fileops.c` (killed copies, full disk), and the path separators in tests |
| `packaging/linux/` | The Linux packages: `all.sh` (all of them), the containers (`Containerfile*`: old glibc, arm64, Alpine), `rust.sh`, `build.sh`, `helpers.sh` (programs of other projects), `package.sh`, `PKGBUILD`, the desktop files |
| `packaging/rescue/` | The rescue stick (feature 196): `build.sh` makes a raw image from the `.deb`, `rootfs/` is the system (also `rescue-share`, `rescue-drivers`, `rescue-net`), `make-base.sh` the base, `test.sh` and `test-pc.sh` start it in qemu, `test-scripts.sh` tests the scripts. See its README.md |
| `tools/linux/test_a11y.sh` | A test that reads and uses the window as a screen reader (AT-SPI). The bridge is `src/backend/atspi_linux.c` in Bare |
| `tests/test_names.c` | Unusual file names through each part, on both systems |
| `tools/linux/test_distros.sh` | Installs the packages in a container of each system, makes a capture and removes them |

### macOS preview

| File | Job |
|---|---|
| `cmake/macos.cmake`, `.github/workflows/macos.yml` | Mac targets, tests, bundle and DMG. On Mac runners: the core tests, and the app with its disk image (by hand, or from Release) |
| `plat/mac/file.c` | UTF-8 paths, errors, file handles, volume space, file identity and bulk reads |
| `plat/mac/browser.h`, `plat/mac/browser.m` | Tabs, history, file list, FSEvents, clipboard, file actions, updates and Mac `ui_cmd` for the shared registry |
| `plat/mac/main.m` | Startup, Bare window and input on Metal |
| `plat/mac/native.m` | AppKit window, sidebar, tabs, table, menu bar, drop targets and Quick Look thumbnails |
| `plat/mac/tools.m` | Spotlight, fallback walk, ripgrep, Quick Look, mpv socket, VLC launch and 7zz |
| `plat/mac/vlc.m` | ConquerorVLC with libVLC 3, including software video for a VM |
| `tests/test_mac_files.c`, `tests/apfs.sh` | POSIX fixtures and two temporary APFS images |
| `tests/test_mac_browser.m`, `tests/mac_helpers.sh` | Navigation, commands, search, change events, copies, mpv test server and archive checks |
| `tools/mac_helpers.sh`, `tools/mac_package.sh` | Universal helpers, licenses, code signatures, optional notarization and DMG checks |

## Where the documents are

- `docs/plans/m<N>-<topic>.md`: the design of each milestone feature. Read the plan before you change a feature.
- `docs/plans/m21-linux-port.md`: the plan of the Linux version. `tools/linux/prepare.ps1` and `tools/linux/vm_setup.sh` prepare the Arch VM for it.
- `docs/notes/product-voice.md`: the voice rules and the term list for all text that a user reads.
- `docs/notes/features.md`, `build.md`, `testing.md`: the feature detail, the build options and the test procedures that README.md refers to.
- `docs/notes/memory.md`: what the memory of the app is, in each look, and how the processor draws a window.
- `docs/notes/ci.md`: the GitHub workflows, the steps of a release, the version rule, the secrets and the tests that do not run there.
- `docs/notes/*-wording.md`: the UI words of each area.
- `docs/notes/release-0.2.0.md`: the checklist of the Windows release: what the owner does, and what is checked.
- `docs/notes/release-test-0.2.0.md`: the full test before the release, for the main PC: start time, workflows, disks and disasters, Linux, the gates.
- `docs/notes/m23-test-report.md`: the test matrix of Repositories, the Library, the photo columns, document search and Games, with the open points.
- `docs/notes/`: technical notes (for example `schema.md`, `commands.md`, `transfer-engine.md`, `rules.md`).
- `docs/agents/`: the instructions for each assistant. `docs/agents/claude-models.md` tells how Claude divides
  work between Opus and Sonnet (and Fable, for difficult design).

# Writing rules for Claude

Write all English text in ASD-STE100 Simplified Technical English (STE). This applies to replies to the
owner, HANDOFF.md entries, TASKS.md items, documents under `docs/`, README.md, code comments and commit
messages. For UI text, the wording notes under `docs/notes/` decide the words, and STE decides the
sentence structure.

The most important STE rules:

- Use approved words with their approved meaning only. Use one word for one meaning, and use the same
  term for the same thing every time (for example, always "folder", never "folder" and "directory" mixed).
- Technical names (Win32 functions, file names, UI labels, product names) are allowed as they are.
- Write short sentences: 20 words or fewer in procedures, 25 words or fewer in descriptions.
- Write one instruction in one sentence. Write procedures as numbered steps, with the verb first
  (imperative mood): "Build the Conqueror target", not "The Conqueror target should be built".
- Use the active voice. Use the passive voice in descriptions only when the doer is not known or not
  important.
- Use only simple verb tenses: simple present, simple past, simple future. Do not use "-ing" forms as verbs.
- Do not use phrasal verbs when a single verb is available ("remove", not "take out").
- Write paragraphs of six sentences or fewer, with one topic in each paragraph.
- Use articles ("the", "a") and do not leave them out to make text shorter.
- Use no more than three nouns in a noun cluster. Break longer clusters with "of" or "for".
- Write warnings and cautions as clear commands, and put the reason after the command.
