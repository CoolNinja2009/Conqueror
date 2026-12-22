# Conqueror

A Windows 11 file manager written in C11 on the [Bare](../Bare) UI framework. See
[PRODUCT_SPEC.md](PRODUCT_SPEC.md) for what it is meant to become.

Conqueror also runs on [Linux](#linux), and milestone 17 has a [macOS preview](#macos-preview). The feature list below describes Windows.

It has three appearances, switched from the dock's More menu:

- **Liquid** (the default) is its own design. Glass is kept for what floats or navigates: the window sheet,
  the navigation pane, the command dock, menus and the command palette. Content sits on flat tinted surfaces
  with a hairline. Everything is set in Inter (built into Bare); a name with characters Inter
  lacks (Cyrillic, Greek, CJK, Korean...) is drawn in Segoe UI, Microsoft YaHei or Malgun Gothic. One mark means "here" everywhere: a slim accent rail, which slides between places in the
  navigation pane and marks selected rows. Colour is used with meaning: the accent, amber for a drive past
  85%, red past 90%, a colour per known folder, and the window buttons' amber, green and red.
- **Home** (Liquid) is a dashboard: the date and greeting with what needs attention (a drive running out of
  room), one storage meter for the whole PC split into each drive's share, the known folders as a strip of
  tiles, the drives as meters that grow in, and the files you opened lately (from Windows's Recent list).
- **Normal** reproduces Windows 11 Explorer's layout, as the spec asks.
- **Nexus** is a dark workspace with a storage gauge, coloured folders, file cards and an Inspect pane.

Settings > Appearance also has the themes Compact, Ember and Paper. You can change the accent colour, the corners and the row height,
save the result as your own theme, and import or export a theme file. The format is in [the Theme SDK](docs/theme-sdk/README.md).

Conqueror can also replace the Open and Save dialogs of other apps (Settings, "File dialogs", off by default). Apps that use the old
Windows functions, and apps that run as administrator, keep the Windows dialog. See [the list](docs/notes/file-dialogs.md).

Both follow the Windows light/dark theme, accent colour, reduced motion and high contrast settings, or
a theme you pick. Settings > Appearance > Motion can also be set to Full or Reduced, and Liquid's glass can be
Frosted, Clear or Opaque (solid surfaces, with no desktop behind them).

## What works (milestone 1, Navigation)

- **Folders**
  - Real enumeration on a worker thread.
  - The first rows of a big folder appear after 90 ms, then more arrive in batches; small folders appear once, already sorted.
  - Natural order ("file 2" before "file 10"), folders first, sorting by name, date, type or size.
  - Hidden items on request.
  - Live updates when the folder changes, debounced so a burst of writes is one refresh.
  - Each state has its own screen and recovery action: loading, empty, not found, access denied, drive not ready, and no filter matches.
- **Tabs and history**
  - New, close and reopen closed tabs (Ctrl+T, Ctrl+W, Ctrl+Shift+T).
  - Ctrl+Tab and Ctrl+1–9.
  - **Move tab to a new window** in Ctrl+K carries the tab's history, layout and current view to a second window.
  - Back, Forward and Up (Alt+Left, Alt+Right, Alt+Up, Backspace). Up lands on the folder you came from; Back restores the focus and scroll position.
- **Selection**
  - Click, Ctrl and Shift clicks.
  - Arrow keys, Page Up/Down, Home and End with Shift and Ctrl.
  - Space, Ctrl+A and Esc.
  - Type-ahead.
  - Ctrl+Shift+C copies paths.
- **Views:** Details with resizable, sortable columns, List, and Thumbnails. Details can show a Length column for videos.
- **Preview pane** (Alt+P): a picture or the big icon, metadata, and the start of text files.
  On Windows x64, selecting a PDF shows its first page. PPTX, PPTM, PPSX, PPSM and ODP show a saved
  cover image or a text excerpt. Older PPT and PPS files use the Windows thumbnail provider when available.
  DOCX, XLSX, ODT and ODS show text excerpts. Spreadsheets may show stored strings out of cell order.
  If the helper cannot show a preview, the icon stays in place.
  Press Enter or double-click to open the document in the Windows default app.
- **Home and This PC:** known folders and drives with capacity bars.
- **Address bar** (Ctrl+L, Alt+D, F4, or a click on the Liquid title or current folder breadcrumb) works like Explorer's:
  - A folder or file path opens it.
  - `cmd`, `cmd /k …`, `cmd /c …` and `>command` run in the current folder.
  - Programs with arguments are found via App Paths, then PATH (never the browsed folder).
  - Protocols such as `ms-settings:` and `shell:` targets open.
  - A path that doesn't exist never runs. You get Search and Run in Command Prompt instead.
  - A pasted multi-line command asks before it runs.
  - Typing and arrow-key suggestions never run anything.
- **Search box** (Ctrl+F): filters the current folder as you type, then searches it and every folder below it
  once typing pauses. Ctrl+Shift+F searches the folders you include in global search.

## Search (milestone 2, in progress)

The search box searches the open folder and everything below it, on a worker thread, without an index yet.

- **Results:**
  - Shallow matches arrive first, and the first rows show within about 150 ms.
  - Ranking puts exact names first, then names that start with the query, then matches at a word start, then
    the rest. Ties break the same way on every run.
  - Click a column to sort all the results instead. The Type column becomes Folder, showing where each result
    is.
- **Scope and status:** the scope stays in view ("7 results in Documents and its subfolders"), along with any
  folders that were skipped because they couldn't be read.
- **What it skips:** junctions and links, and hidden items unless *Hidden items* is on.
- **Keys:** Enter opens the selected or first result, and Ctrl+Enter opens its folder with the result
  selected. Down moves into the results, and Esc clears the box.
- **Query syntax:** words (all must match), `"quoted phrases"`, `-exclusions`, `*` and `?` wildcards, `src\ui`
  for paths, `ext:jpg;png`, `size:>10mb` (also `1mb..5mb`, `empty` to `huge`), `date:today` (also `yesterday`,
  `week`, `month`, `year`, `2026-12-04`, ranges), `folder:`, `file:`, `tag:work`, `label:red` and
  `regex:^img_\d+`. Regular expressions support `.`, `[]`, `\d`, `\w`, `\s`, `*`, `+`, `?`, anchors and `|`,
  but not groups yet.

### Searching inside files

The page button at the end of the search box (it reads *Contents* while on) searches the text of every file
in the folder and below it with [ripgrep](https://github.com/BurntSushi/ripgrep).

- **What you type:** the whole text is matched as typed, ignoring case. Start it with `regex:` for a regular
  expression in ripgrep's syntax. The search starts once typing pauses for 300 ms.
- **Results:** one row per file, with the first matching line under its name, the match marked, its line
  number and how many more lines match (counted up to 100). Long lines are cut around the match.
- **What it skips:** files that are only online (OneDrive and other cloud placeholders, so nothing is
  downloaded; the count shows in the status line), junctions and links, binary files, and hidden items unless
  *Hidden items* is on. `.gitignore` files are not applied: every file is searched.
- **Online-only files, after asking:** *Search online-only files* on the No matches card, or **Search online-only
  files too** in Ctrl+K, asks first (reading them downloads them, and they stay downloaded), then runs the same
  search again with them included. The choice covers that one search: new text or another folder leaves them out
  again.
- **Errors:** a pattern ripgrep refuses shows its reason ("unclosed group"). Without ripgrep the box says so.
- **Finding rg.exe:** `%CONQUEROR_RG%`, then next to `Conqueror.exe`, then the folders on `PATH` (never
  the current folder). The build and the installer put ripgrep 16.0.0 next to `Conqueror.exe`.
- **Cancelling:** rg runs in a job object, so a new search, a closed tab or quitting stops it at once, and its
  list of files to skip is a temporary file that Windows deletes when it closes.

### Everywhere, examples and Back

- **Ctrl+Shift+F** searches the folders you include. Open a folder and choose **Include in global search** from
  its background menu or from Ctrl+K. The selection is saved per user. From Ctrl+K, search for **Remove global
  search folder** to drop a location, including one that's offline. Searching from Home uses the same scope and
  shows the number of selected folders. Each root takes a turn, so shallow matches across roots arrive early.
  Results show their containing folder, and missing or unreadable folders are counted as skipped. The Contents
  switch is available when a filesystem folder is open.
- **Examples:** while the box is focused and empty, a menu under it lists queries to try (`ext:pdf`,
  `size:>100mb`, `date:week`, a phrase, an exclusion, `folder:`, `regex:`), or ripgrep patterns in Contents
  mode. A click puts the example in the box and keeps typing there.
- **Back** brings a search back: its text, mode and order run again, with the item you had selected.

- **The goz index:** choose **Use goz whole-drive index** in More to use an installed and running
  [goz](https://github.com/mustafaahci/goz) service for folder searches. Until you change this option, it is on
  when the goz service is installed (for example by the setup's *Fast search service (goz)* option), else off.
  It requests up to 100 candidates first, validates each candidate against the current user's access to its
  containing folders, and applies the full query to live metadata. An unavailable service falls back to
  a walk. Interrupted indexed results are marked incomplete, and replacing the query cancels the old one.

Global search maintains a per-user SQLite filename index of the selected roots. It walks the roots while the index
is being built, refreshed, or paused, and checks current permissions and metadata before showing indexed results.
Ctrl+K offers **Pause or resume local indexing**, **Rebuild local search index**, and **Remove local search index**.

## File operations (milestone 3, started)

- **New folder** (Ctrl+Shift+N, or the command bar and dock): asks for a name, offering "New folder" (or
  "New folder (2)" when that's taken), then selects the folder it made.
- **Rename** (F2): one item at a time. Asks before changing a file's extension, and a change of case alone works.
- **Delete** (Delete): moves the selection to the Recycle Bin after asking; Enter confirms. **Shift+Delete**
  deletes permanently after a confirmation that lists the names and needs a click. Deleting goes through the
  Windows shell, as Explorer's does: an item too big for the Recycle Bin gets Windows's own warning before
  anything is deleted for good. A drive itself is never deleted. The toast of a delete to the Recycle Bin has
  Undo (Ctrl+Z), which puts the items back from the Recycle Bin when their names are free.
- **Checks:** names Windows refuses (`\ / : * ? " < > |`, CON, NUL, COM1 and the rest, `.`, `..`, a space or
  period at the end, more than 255 characters) are explained before anything happens. A name that's taken is
  never replaced. An item open in another app, a read-only drive and a missing permission each say what to do.
  The wording follows `docs/notes/file-ops-wording.md`.
- **After:** a toast says what happened, with counts when only some items could be deleted, and the selection
  drops items that are gone.

- **Drag and drop:** files dragged from Explorer, the desktop or another app drop on a folder row or tile, on the
  list (into the folder it shows), and on pinned folders and drives in the sidebar. As in Explorer, it moves on the
  same drive and copies to another; Ctrl copies and Shift moves. Selected items drag the same way inside the
  window, with a label at the pointer saying what a drop would do, and Esc cancels. Past the window's edge the drag
  continues as Windows's own, so Explorer and other apps take the items. Drops get the same checks, the question
  about taken names, the transfer panel and Undo as Paste. Shortcuts (Alt) aren't made.
  Dropping files on an `.exe`, `.com`, `.bat` or `.cmd` opens that program with the file paths as arguments;
  the source files stay in place.
  `CONQUEROR_DND_LOG=<file>` logs what the drag code decides.
  `CONQUEROR_PREVIEW_LOG=<file>` logs each change of the preview pane state, one line for each change: the time in ms, the name, the class of the file (text, binary, unknown or none) and the state (classic, blank, frame, opening, editor, big or notice).
  A run with no such variable writes no log.
- **Copy, cut and paste:** filesystem selections use the Windows Shell OLE data object, with Unicode paths and
  Shell identities where available. Conqueror flushes its clipboard data at exit so copied files stay pasteable.
  In a folder, Paste also offers to save clipboard text as a UTF-8 file or a screenshot as a PNG, with an editable name.
- **Add to New Folder** moves the selection into a folder you name. Search results from multiple parents ask for
  an explicit destination parent. Undo restores the moved items and removes the created folder if it is still
  the original folder and empty.
- **Move to Folder** and **Copy to Folder** let you choose a pinned folder, recent folder, the other pane, a
  typed path or the Windows folder picker. The sheet shows the selection and destination before the transfer.
- **Open with Code** opens the current folder or selection in a single VS Code invocation. Choose **Locate Code**
  in Ctrl+K to configure a different installation.

- **Bulk rename** (F2 with more than one selected): a new name with `#` for a number ("Trip ###" makes Trip 001,
  Trip 002...; without `#`, " (1)", " (2)" are added), find and replace (match case, and whether the extension is
  included), and lower, UPPER or Title case. Every item shows before and after as you type, and the ones that can't
  be renamed say why (the name is taken, two would get the same name, Windows refuses it). Names other items in the
  batch have now work too (a chain, or a swap), through a temporary name. Nothing is ever replaced. Undo renames
  them all back.
- **Split view** (View menu, or "Split view" in the palette): a second pane beside the first, each with its own
  folder and history. A click anywhere in a pane, or F6, gives it focus; the address bar, keys and commands act on
  the focused pane. "Copy to the other pane" and "Move to the other pane" in the palette show where the items go
  and ask first; dragging from one pane into the other works like any drop. Ctrl+W in the second pane, or its close
  button, closes it.
- **Share** (command bar, dock, context menu, palette): Windows' share sheet for the selected files, where this
  Windows has it. Folders can't be shared; the toast says to share the files inside.

## Archives (milestone 5)

An archive opens as a tab: double-click a `.zip`, `.7z`, `.tar`, `.tar.gz`, `.rar` or other archive, or give its path
on the command line. Folders in the archive open like other folders, and Back, Up and the breadcrumb work. The
search box filters the current archive folder. Double-click a file to extract it to a temporary folder and open it.

- **Extract all…** and **Extract selected…** ask for a destination (the archive's folder plus its name). Names that
  are already there get the `Name already in use` question: Replace, Skip, Keep both, or Cancel, with "Apply to
  all".
- **Test integrity** reads every entry and shows a toast when the archive is intact.
- **Quick ZIP** and **Quick 7z** (command bar, context menu, palette) compress the selection next to it after a
  short review. **Compress…** opens a sheet with the output name, destination, format, preset, thread limit,
  solid mode, split volumes, AES-256 encryption and encrypted file names, and a summary with the estimated memory.
- **Add files…**, paste (Ctrl+V) and drop add files to the archive folder. **Rename** (F2) and **Delete** (Del)
  change entries. Each change writes a new archive, tests it with the same password, and only then replaces the
  old archive. If the archive changed on disk after Conqueror read it, nothing is changed.
- The preview pane shows text and picture entries from a temporary copy.
- An encrypted archive asks for its password. A 7z with encrypted names shows no names until the password is
  correct, and its names stay encrypted after a change. The password stays only in memory, and Conqueror forgets
  it 30 seconds after no tab shows the archive.
- Jobs show in the transfer panel with progress, Cancel and their outcome.
- The installer has an option, off by default, that adds Conqueror to Open with for archive types. It doesn't
  change your default apps.

| Format | Open and extract | Create | Add, rename and delete | AES-256 encryption | Hide file names | Split volumes |
| --- | --- | --- | --- | --- | --- | --- |
| ZIP | Yes | Yes | Yes | Yes | No | Yes |
| 7z | Yes | Yes | Yes | Yes | Yes | Yes |
| tar.gz | Yes | Yes | No | No | No | No |
| RAR | Yes | No | No | No | No | No |

A plain `.tar` can also be changed. Other formats that 7-Zip reads (for example `.cab`, `.iso`, `.xz`) open and
extract only. A split archive (`.001`) can't be changed. Unavailable commands are disabled, and their tooltip
gives the reason.

Selected entries drag out of an archive tab: a drop on a folder extracts them there, and a drop on another app
extracts them to a temporary folder when that app asks for the files. The Compress… sheet has Method, Dictionary
and Save preset… (passwords are never saved). Before it starts, it checks that the selected items didn't move or
change since the sheet opened.

## Folder sizes (milestone 5)

Conqueror shows the size of each folder in the Size column, beside the name in List, and below the name on a tile.
It calculates the sizes of the visible folders in the background and keeps them in `state.db`, keyed by the volume
and the folder ID, so a rename or a move on the same volume keeps the size.

- The size is the logical size: the sum of the file sizes, read from the folder listings. Conqueror opens no file,
  so online-only files are not downloaded. Each hard link counts once for each name. Junctions and symbolic links to
  folders are not followed and not counted.
- A folder with an unreadable subfolder shows `At least {size} ({count} folder skipped)`. Only a complete, empty
  folder shows `0 KB`.
- Network, removable and cloud folders are calculated only when you choose Calculate now.
- Calculate now and Recalculate are in the context menu, the More menu and the command palette. The setting
  "Calculate folder sizes automatically" is in Settings > Files, the More menu and the palette.
- Sort by Size puts folders in order of their totals. Folders with no total come after the others.
- Stop the pointer on a size for 500 ms, or the keyboard focus on a folder for 800 ms, to see the exact bytes, the
  counts, the calculation time and whether the total is cached.
- A watcher marks a folder as changed when something below it changes, and Conqueror calculates it again.
- Limits: a volume without file IDs keeps sizes for this run only. An external USB disk that Windows reports as a
  fixed drive is calculated automatically. ReFS file IDs are cut to 64 bits.

## Saved state

Settings, pinned folders, tabs, folder views and history are kept per Windows user in
`%LOCALAPPDATA%\Conqueror\state.db` ([SQLite](https://sqlite.org/)). `CONQUEROR_STATE_DIR=<folder>` uses another
folder for a run, which tests and fixtures do.

- **Writing:** one background thread writes, in batches, so the window never waits on the disk. Whatever is
  queued is written on a clean exit.
- **Upgrades:** numbered migrations in `src/db.c`, applied in one transaction. A file from a newer
  Conqueror is left untouched.
- **Problems:** a damaged file is kept as `state.db.damaged-<time>` and a fresh one is started. A read-only
  file, or one from a newer version, is read but not written that run. Either way Conqueror says so once.
- **Network folders** (a redirected `%LOCALAPPDATA%`) use a rollback journal instead of WAL.

What's saved now:

- **Settings:** Liquid or Normal, the theme (following Windows, dark or light), the motion (following
  Windows, full or reduced), frosted, clear or opaque glass, hidden items, the preview and navigation panes,
  and the details columns' widths. High contrast follows Windows. A run with `CONQUEROR_APPEARANCE` set saves none of them, so a capture never
  changes your choices.
- **Pinned folders:** right-click a folder (in the list, the sidebar or Home), or a folder's empty space, and
  choose Pin to sidebar or Unpin from sidebar. A pin's own menu in the sidebar also has Move up and Move
  down. Up to 32 pins. Until you change the list, it is the known folders (Desktop, Downloads, and so on).
  A pinned known folder is kept as that folder (`known:music`), not a path, so it opens wherever Windows and
  Explorer have it, even after it's moved (Properties > Location), and a pin saved with its old place follows too.
  A pinned folder with the name of a known folder (for example F:\Music) shows the icon of that known folder.
  Replace… in the menu of a pinned folder puts a different folder in its place.
- **Folder icons:** Conqueror draws its own folder, drive and place icons (`res/icons.pack`, made by
  `tools/make_folder_icons.py`). To give folders an icon of their own, right-click them (or a folder's empty
  space) and choose Change icon…, or type `:icon`. Choose one of 15 colours and one of more than 100 emblems,
  or choose a picture of your own (PNG, ICO, JPEG, BMP, GIF, WebP or TIFF). Conqueror keeps a copy of the
  picture in its state folder. Use the standard icon removes the folder's own icon. Only Conqueror shows these
  icons: the folder is not changed, so Explorer shows the standard icon. A folder that you rename in Conqueror
  keeps its icon. Settings > Appearance > Folder icons has two styles. Colourful (the default) gives each known
  folder its own colour, and shows small icons (32 px or less) as coloured tiles with a large white emblem.
  Classic shows blue folders with the emblem pressed into the front, at every size.
- **Tabs:** the open tabs come back at the next start, each with its Back and Forward history, the focused
  item and the scroll position, and the same tab active. A folder given on the command line opens as one more
  tab. Turn this off with *Restore previous session* in the dock's More menu, or from Ctrl+K. A tab whose
  folder has gone opens on "This folder doesn't exist", and the others open as usual.
- **Closed tabs:** Ctrl+Shift+T reopens the last 16, with their history, across restarts too.
- **Folder views:** the View menu's last section saves the order, layout (details or thumbnails) and column
  widths for *This folder*, *This folder and subfolders* or *All folders* (also in Ctrl+K). Opening a
  folder uses the nearest: its own, then the closest folder above it saved with its subfolders, then all
  folders. The tick and the section's heading show which one applies. *Use inherited view* drops the folder's
  own. Folders match whatever way they are opened (Home, a typed path in any case, a restored tab). With
  nothing saved, a folder keeps the tab's current view, as before. Column widths now belong to each tab.
- **History:** the last 100 folders opened, searches run (Enter, or leaving the box with text in it) and
  commands run from the address bar. Typing in the address bar suggests recent folders whose path contains
  the text, marked *Recent*, and, for a command, commands run before that start with it, marked *Run
  before*; picking one of those only fills the field. Recent searches are listed under the empty search box.
  Windows's own Recent files on Home are not Conqueror's and aren't touched.
- **Clear history** (the dock's More menu, or Ctrl+K) clears recent locations, searches, closed tabs and
  command history, each on its own, after asking. Pinned folders, saved views and open tabs stay. *Remember
  commands I run* turns command history off without clearing it. *Clear playback history* removes saved
  video positions and watched status. *Clear thumbnails* removes the saved video lengths and the fallback posters
  Conqueror made (the posters Windows keeps in its own thumbnail cache, shared with Explorer, stay).
- Tabs are written when they change, at most every 2 seconds, and on exit. A forced-look run
  (`CONQUEROR_APPEARANCE`) neither restores nor saves them.

## Watch history (milestone 4)

- **What's kept** (`src/watch.c`, migration 6): how far each video was played, its length when known, and
  whether it was watched. A video is known by its volume and file ID, so renaming or moving it on the same
  drive keeps its progress; search results are found by path. A file replaced under the same name or ID (its
  size or modification time changed) starts again.
- **The bar:** video rows show a short bar after the name; thumbnails show one along the bottom of the
  picture, with a *Watched* chip once played through. When the length isn't known, "12 minutes in" shows
  instead.
- **Continue watching** in View or Ctrl+K shows videos with unfinished playback. **Last watched** in Sort orders
  videos by recent playback. **Private playback** in Ctrl+K switches history recording for new playback sessions.
- **Mark watched** and **Clear progress** are in the context menu for selected videos and in the palette.
- **Playing in mpv** (`src/player.c`): hover or focus a video's tile for **Play**, or **Resume** and **Start over**
  once it has progress; the same are in the context menu and the palette. Double-click or Enter on a video
  resumes it too, always in the preferred player (Conqueror Player, or VLC in Settings), whatever Windows' app
  for the type is. With no player, Windows' app opens it and Conqueror offers a player. Double-click or Enter on
  an audio file (mp3, flac, wav, ...) plays it from the start in the same player, with its visualiser. Audio gets
  no watch history and is not in Continue watching. A player started outside Conqueror (from
  Explorer, say) can't be followed, so it saves no progress. Conqueror starts mpv with
  `--input-ipc-server` on a pipe with a random name, talks to it only if that pipe belongs to the mpv it started,
  and saves the position every 5 s while playing, on pause, after a seek, when the file ends (watched), when a
  playlist moves on, and when mpv quits or crashes. mpv is found from the `player.mpv` setting, `CONQUEROR_MPV`,
  Conqueror Player (below) when it's installed, mpv.exe next to Conqueror.exe (or in an `mpv` folder there),
  PATH, winget's Links folder, then Windows' App Paths entry (where mpv's installer registers it). Closing
  Conqueror saves each player's place and leaves mpv playing, untracked from then on. **Locate mpv** in Ctrl+K picks
  `mpv.exe` (or `ConquerorPlayer.exe`) to use and saves it in the `player.mpv` setting.
- **Conqueror Player** (`src/play`): ConquerorPlayer.exe is mpv as a library (libmpv-2.dll, loaded at run
  time) in a window of Conqueror's own, with its controls drawn by Bare. It takes mpv's command line and
  serves mpv's IPC, so Conqueror follows it exactly as it follows mpv.exe (and saves it as `mpv`), and it reads
  mpv's own `mpv.conf`, `input.conf` and scripts (all but those that replace mpv's on-screen controls, such as uosc
  or ModernX, which would draw a second set over ours). Three windows, from the bottom: Bare's window, which takes all
  input; mpv's video window over it; and a layered "face" window on top that shows each frame Bare draws
  (`bare_window_frames`) with per-pixel alpha, so the controls' edges, corners and shadows blend smoothly with
  the video. Windows can't make a GPU swapchain window see-through, so Bare's own picture stays hidden. The two
  upper windows are owned by Bare's window and transparent to the mouse. Controls:
  - a seek bar with the buffered part, chapters, an A-B loop, and a frame from where the mouse is (a second,
    hidden mpv grabs it, `src/play/thumbs.c`);
  - play, previous and next in the folder's playlist (mpv's `autocreate-playlist`), the time (click for the time
    left), speed, playlist, audio and subtitle tracks (and loading subtitles), volume, fullscreen;
  - **Up next**: at the end of a video, a card counts down 8 s, then the next video in the folder plays unless
    cancelled (mpv's `keep-open=always` keeps each file on its last frame);
  - **picture in picture** (Alt+P or the button at the top): a small window above everything in a corner;
  - right-click for everything, including screenshots, statistics and **All mpv options, commands and keys**
    (Ctrl+,): every option mpv has, with its choices and default, changed live and kept in
    `%APPDATA%\Conqueror\player.conf`; any mpv command; every key binding;
  - **the keyboard**: Tab and Shift+Tab move through the controls (they stay on screen while one has the focus),
    Enter or Space presses the focused control, the arrow keys move a focused Volume, and Esc gives the keys back
    to mpv. A menu opened from the keyboard takes the focus, and the focus goes back to its button when it closes.
    In a window narrower than 560 pixels, Volume and Mute are in the Audio track menu.
  - **the visualiser** (`src/play/vis*.c`): a file with no video shows an ASCII spectrum or 3D Particles (a ring and
    particles) that move with the sound, in step with mpv. It reads the samples through the bundled ffmpeg, so a
    network stream, an archive entry and an EDL show an idle animation, and the **Visualiser** tab of Ctrl+, sets the style and the options.
  Every other key goes to mpv as a keypress using mpv's own Windows key names: special keys and the keypad (both with
  Num Lock on and off, told apart from the navigation keys by the extended-key bit) by their mpv names, all other
  keys by the text the current layout produces with Shift and Caps Lock applied, and mpv's modifier state (Left
  Ctrl + Right Alt is AltGr, a character rather than a chord). So mpv's default bindings and any bindings in the
  user's `input.conf` all work: Ctrl++ / Ctrl+KP_ADD adjust audio delay, Alt+arrows pan, Ctrl+arrows jump between
  subtitles, KP1–KP9 and Ctrl/Alt+KPn scale, pan and rotate, `[` `]` change speed, and the mouse's Back/Forward
  buttons are MBTN_BACK/MBTN_FORWARD. The pointer's position goes to mpv (its `mouse` command) on every move and
  before every key, so Ctrl+wheel zooms around the pointer, and Ctrl+drag on the picture is mpv's drag-to-pan. Each
  wheel message is one keypress scaled by the notches turned, with the modifiers held when it came. A section of
  weak bindings (`conqueror`) sits over mpv's built-in ones, below `input.conf`: Alt++ / Alt+- / Alt+KP_ADD /
  Alt+KP_SUBTRACT / ZOOMIN / ZOOMOUT zoom toward the pointer too (toward the middle when the pointer is outside),
  and the unshifted plus key works as plus: Alt+= zooms in, Ctrl+= adds audio delay. Double-click or Enter-with-Alt for
  fullscreen; a single click pauses. The controls hide after 2 s of stillness while playing.
  The build copies libmpv-2.dll from `SPLORER_LIBMPV_DIR` (default `../libmpv`, the shinchiro build); without
  it the player isn't installed.
- **Scrubbing video tiles** (`src/ui_files.c`): rest the mouse on a video's picture and moving across it shows a
  frame from that far into the film, with the time, through the same hidden mpv as the player's seek bar (only
  when Conqueror Player is installed; never for an online-only file). The file is let go of 1.5 s after the
  mouse leaves, so it can be renamed or deleted.
- **No player at all** (`src/ui_getplayer.c`): Play opens the video in Windows' default player and a sheet offers
  **Install mpv** or **Install VLC** (winget, `shinchiro.mpv` or `VideoLAN.VLC`, in a console window of its own)
  and **Don't show this again** (the `player.offer` setting). When winget is done, the player is chosen and the
  next Play uses it. Without winget the button opens the player's download page.
- **Playing in VLC** (`src/plat/win/apps/vlc_helper.c`): ConquerorVLC.exe, built next to Conqueror.exe, is a small
  player window around LibVLC 3.0. It has a control strip (play/pause, time, a bar to click or drag), fullscreen,
  audio and subtitle track menus on right-click, and keys: Space or K, Left/Right 5 s (Ctrl 30 s), J/L 10 s, Home,
  Up/Down and the wheel for volume, M, A for the next audio track, S or V for subtitles, F, Enter or a double-click
  for fullscreen, Esc, Q. It loads LibVLC at run time from a `vlc` folder next to Conqueror.exe, then
  `CONQUEROR_VLC_DIR`, then an installed VLC, and refuses anything but 3.x. It creates its own pipe (first
  instance only) and sends the same events mpv does, so watch history treats both the same, saved as `mpv` or
  `vlc`. **Play videos in mpv** and **Play videos in VLC** in the palette set the `player` setting. When the
  chosen player isn't installed, the other one plays. With both installed, the context menu also has
  **Play in VLC** (or **Play in mpv**). To ship LibVLC with the app, configure with
  `-DSPLORER_VLC_RUNTIME=<the folder from vlc-3.0.x-win64.zip>`: its DLLs, plugins and license go to `bin/vlc`,
  `plugins.dat` is made there, and the installer takes them along.
- **The installer** has a **Conqueror Player** option, on by default, that puts ConquerorPlayer.exe and
  libmpv-2.dll (with mpv's license and where its source is) next to Conqueror.exe. Without it, Play uses mpv
  or VLC if there is one, else the sheet above.
- **For the players:** `watch_begin` starts a session, `watch_checkpoint` saves position and
  length, `WATCH_ENDED` marks it watched. A checkpoint from an older session than the newest is ignored, so a
  player closing late can't overwrite a newer one, and Clear wins over a player still open. Private playback
  saves nothing. A watched video resumes from the start.

## Posters and lengths (milestone 4)

- **Posters:** a video tile shows the picture Windows' thumbnail providers make for it (what Explorer shows, kept
  in Windows' thumbnail cache), and decodes a frame itself only when there's none. Pictures load newest first on
  Bare's workers, and one scrolled away before its turn isn't read. An online-only file (OneDrive and other cloud
  placeholders) is never opened, so nothing downloads: it shows a thumbnail only if Windows already has one.
- **Lengths** (`src/media.c`, migration 7 `media_cache`): read from each visible video's properties
  (System.Media.Duration, Explorer's Length) on one background thread, at most 64 waiting, newest first; a row
  scrolled away is dropped from the queue. They're kept on disk (up to 20,000, matched by size and modification
  time) and show at the bottom right of a tile. Every video tile has its progress bar under the picture: an empty track
  until it's played. The progress bar uses them until a player reports its own. A
  property handler that takes over 10 s is given up on and the file shows no length.
- **Fallback posters:** when the thumbnail providers and Bare find no image, an available `ffmpeg.exe` runs in a
  separate process for that tile. It is found through `CONQUEROR_FFMPEG`, next to Conqueror, or on `PATH`. One
  decode runs at a time, scrolled-away requests are dropped, and cached posters are bounded. **Clear thumbnails**
  also clears these fallback posters. Online-only videos use the Windows thumbnail cache.

## Menus and the command palette

- **Right-click** an item, a selection, a folder's empty space, a Home tile, a drive or a sidebar place. You get:
  - **Items:** Open, Open in new tab, Open file location (search results and recent files), Open with,
    Cut, Copy, Rename, Delete, Copy as path, Open in Terminal, Properties.
  - **Empty space:** View and Sort as chips, New folder, Paste, Undo, Select all, Open in Terminal, Copy
    folder path, Properties.
  - **Every menu** ends with **Show more options**, the Windows shell's own menu with everything extensions add
    (Send to, Share, 7-Zip and so on).
  - **Keys:** Up/Down/Enter/Esc work in the menu. Shift+F10 or the Menu key opens it at the focused item (the
    folder's own menu when nothing is selected), and Alt+Enter shows Properties.
- **Without a mouse:** F6 (Shift+F6 back) moves the keys between the sidebar, the folder and the second pane.
  In the sidebar, on Home and This PC, and in the Sort, View and More menus, the arrows move to the nearest item
  that way, Home and End to the first and last, Enter or Space opens it, and Shift+F10 its menu; Esc leaves the
  sidebar. A ring marks where the keys are until the mouse is used. Tab walks the buttons; Enter or Space
  presses the one with focus, and an arrow hands the keys back to the files.
- **Ctrl+K** opens the command palette. It finds commands (with their shortcuts), places, drives and open
  tabs. A typed path opens directly, and the last row searches every folder and drive for the text.

## Commands (milestone 7)

All menu, toolbar and palette actions are commands in one registry (`src/ui_commands.c`). Each command has a
name, an optional subcommand, typed arguments, help, and a mark when it changes files. The menus and Ctrl+K run
the same commands. `docs/notes/commands.md` lists them all.

- **Type `:` in the address bar** to type a command, for example `:view list`, `:sort date descending`,
  `:copy "D:\Backup" {sel}` or `:go Projects`. A badge shows *Command* while you type one. A `:` command is never
  a path or a program: Windows does not permit `:` in a name.
- **The dropdown** lists commands, then subcommands, then the values of the argument under the caret: choices,
  folders and files of the current folder (or of the folder that you typed), and a link from the clipboard.
  The first row shows the usage, or the error that Enter would give. An error keeps the text in the field.
- **Keys:** Tab puts the highlighted (or the first) row into the field. Up and Down move the highlight only.
  Typing, Tab and the arrows never run a command. Enter runs it.
- **`:help`** lists the commands, and `:help <command>` shows the subcommands, the arguments and their values.
- **Ctrl+R** searches the commands run before. Tab or Enter puts one in the field; Enter again runs it.
- **Placeholders:** `{sel}` (the selected items), `{dir}` (the current folder) and `{clip}` (the first line of
  the clipboard text). The dropdown shows the command with its placeholders put in before you press Enter. A
  value with a quote (`"`) is refused, so a value cannot add a command of its own.
- **More than one command** (separated by `;`, or a paste with line breaks) opens a review sheet first. The
  commands run one after another and stop at the first error. Each one that changes files still asks first.

## Automation (milestone 11)

Rules run commands when something happens: a file appears in a folder, a time comes, you press a hotkey, or you
choose a row in the item menu. A rule is a few lines of YAML in `%LOCALAPPDATA%\Conqueror\rules`.
`docs/notes/rules.md` gives the format and the limits, and `docs/notes/automation-examples.md` has 20 examples.

- **`:rules show`** opens the Rules sheet: each rule with its state (On, Paused, Off, Needs review, Has errors),
  Pause, Resume, Review and Run now, and the Run log tab. `:rules new` makes a rule file from an example.
- **Safe by design.** A rules file that you did not make, or that came from the internet, needs your review
  before it runs. A rule that changes files shows a dry run first. A rule can move, copy and put items in the
  Recycle Bin. It cannot delete permanently or run a program. A rule that runs too often is paused.
- **Hotkeys and the item menu.** A `hotkey` trigger sets a global hotkey for a rule that is on. A `context`
  trigger adds a row to the item menu when the conditions match all selected items.
- **Lua scripts.** A rule can run `script: sort.lua`, a Lua 5.4 file in the rules folder. A script needs review,
  runs in a sandbox with time and memory limits, and changes files only through rule commands. See
  `docs/notes/rules.md`.
- **Lua** (MIT) runs the scripts. **Libyaml** (MIT) reads the rules files. `THIRD_PARTIES.md` has their entries.

## Code editor (milestone 10)

Text files open in an editor in the preview pane, and in the Editor tab. `docs/notes/code-editor.md` gives the
limits, the encodings, the read-only rules, the save sequence, the failure results and the limits of regular
expressions.

- **Preview pane.** Every text file shows the editor in the pane, with wrap on. The decision is by content: the editor reads
  the first 16 KB of the file, and not the name. A file with no extension, a dot file and an unknown extension
  open as text when the bytes are text. A binary file keeps the classic preview. The empty editor frame shows
  at once for a known text name, and the content loads after 120 ms. You can edit and save it there. When you move
  to another file, a document with changes stays open in the Editor tab, and a toast says so.
  A large file (more than 16 MB, or a line longer than 32 KB) shows the read-only large-file view in the pane. An entry
  in an archive shows the editor after its copy is ready. An archive entry larger than 16 MB keeps the classic
  preview. An online-only file shows a notice.
- **Editor tab.** "Open in editor" (in the pane and in the item menu) or `:coder <file>` opens the Editor tab
  after the folder tabs. It has document tabs, a tool row, the editor (line numbers, minimap, word wrap,
  automatic indentation, brackets, undo) and a status line (line and column, language, encoding, line endings,
  indentation, the read-only reason). Ctrl+S saves, Ctrl+W closes a document and asks first when it has
  changes, and the close of the window asks about all documents with changes.
- **Syntax colours** come from tree-sitter for C, C++, JSON, Markdown, Python, JavaScript, Rust, Bash, YAML and
  Lua, in a document of 2 MB or less.
- **Find and replace** in the document (Ctrl+F, Ctrl+H) take plain text or a regular expression (PCRE2), with
  match case and whole word. Ctrl+G goes to a line, and Ctrl+Shift+O opens "Go to symbol".
- **Find in folder** (Ctrl+Shift+F, `:coder folder [folder]`) searches the text files of a folder and its
  subfolders. The results are grouped by file, and Enter opens the file at the match. "Replace all" opens a
  review sheet with a check box for each file and the text before and after. Only its Run button changes the
  files. It skips a file that changed after the search and a file that is open with changes, and there is no undo.
- **Hex view** (`:coder hex`) shows the bytes of a file of any size, 4 MB at a time, with an offset field.
- **Safe saves.** A save writes a temporary file in the same folder and puts it in place with `ReplaceFileW`, so
  the file keeps its ACL, its streams (the mark of the web) and its links. If a save fails, the original file and
  the text in the editor stay. A file that changed on disk, or is gone, is never overwritten or made again
  without a question.
- **Encodings and line endings.** The editor keeps UTF-8 (with or without BOM), UTF-16 LE and BE, the ANSI code
  page and the line endings LF, CRLF, CR and mixed. It makes a document editable only when the bytes come back
  the same. The status line has a button for the encoding and a button for the line endings. `:coder encoding`,
  `:coder reopen` and `:coder eol` do the same.
- **Changes on disk.** The editor watches the open files. A document without changes loads again by itself. A
  document with changes shows a bar with Compare, Reload and Keep my changes. A deleted or moved file has its own
  bar. `:coder compare` and `:coder reload` do the same.
- **Large files.** A file larger than 16 MB, or with a line longer than 32 KB, opens read-only in a view that
  reads only the lines on the screen. It has Go to line and Find.
- **Tree-sitter** (MIT) with its grammars (MIT) and **PCRE2** (BSD) are built in. `THIRD_PARTIES.md` has their
  entries.

## Default file manager (milestone 14)

Setup has the option **Open folders in Conqueror**, chosen on a new install: folder opens from the desktop and
from other apps then open in Conqueror. Settings > Start-up (or `:fm on` and `:fm off`) changes it later. An update
keeps your choice. If the setting is off and you did not choose, Conqueror asks at start, at most two times. The small helper `ConquerorOpen.exe` gets each open:
it starts Conqueror for a folder, a drive, a share, This PC or Home, and it gives the Control Panel, the Recycle Bin
and other shell folders to File Explorer. `:explorer` opens the current folder in File Explorer.

- **Undo:** turning it off (or `:fm off`, or Undo in the toast) puts back the exact values from before. **For every
  user of this PC** (`:fm on all`) asks for an administrator.
- **Win+E:** newer Windows 11 builds ignore the Win+E setting. **Catch File Explorer windows** (on with the setting)
  closes a new File Explorer window of a folder and opens the folder here. In a test, the window was hidden 47 ms
  and closed 78 ms after it opened.
- **Show in folder:** "Show in folder" in a browser, "Open file location" and the same command of other apps open
  the folder here with the file selected. Before, the app waited 20 s for File Explorer and selected nothing.
- **Notification area** and **Folder jump** (Ctrl+G in an Open or Save dialog of another app goes to the folder you
  had open here last) are options. The helper runs in the background while one of these options is on.
- If Windows removes the setting, Conqueror tells you at start. The uninstaller gives the folder opens back to File
  Explorer. See `docs/notes/default-fm.md` and `docs/plans/m14-default-fm.md`.

## File picker (milestone 18, in progress)

In Settings > Start-up > File dialogs, turn on **Use Conqueror to choose files and folders**. The optional
**Conqueror file and folder picker** component in Setup supplies the default. A saved preference takes priority.
This covers folder selection, adding files to an archive, cover art, folder pictures and locating programs in
Conqueror. Cancel returns to the caller. If the picker cannot start or fails, Conqueror opens the Windows dialog.
Other applications keep their own dialogs.

An application can start the picker directly. Pass each argument separately and redirect standard output.

```text
Conqueror.exe --picker open --dir "C:\Projects" --filter "*.txt;*.md"
Conqueror.exe --picker multi --title "Choose attachments"
Conqueror.exe --picker folder --dir "C:\Projects"
Conqueror.exe --picker save --dir "C:\Projects" --name "Draft" --ext txt
```

The picker returns UTF-8 absolute filesystem paths, one per line. Drain the stream as the process runs and
use the results only after exit code 0. Code 1 means Cancel and 2 means a bad request or output failure.
Save returns a path after checking the name and asking about replacement. The calling program writes the file.
Use a single semicolon-separated filter group. The type button switches between that group and all files.
Alt+N focuses the name field. Ctrl+L edits the location, Ctrl+F searches and Alt+P toggles the preview.

Run `tools\test_picker.ps1 -Exe build-msvc\bin\Release\Conqueror.exe` for keyboard and result checks.
The tests use a separate state database and disposable files beside the test executable.

## Workspaces, plugins and portable mode (milestone 14)

- **Workspaces.** `:workspace save <name>` keeps the tabs (folder, sort, view, column widths), the split view with
  the second pane, and the sidebar and the preview pane with their widths. `:workspace open <name>` saves the open
  workspace first, then opens the other one. Ctrl+Shift+T opens the tabs of before. `:workspace show` (or Settings >
  Start-up) has the Workspaces sheet.
- **Plugins.** A plugin is a folder in `<state folder>\plugins` with `plugin.json` and Lua scripts. It can add
  commands (`:<plugin> <word>`), columns in the details view, previews in Quick look and sidebar sections. A plugin
  runs only after you review it: Trust this version, or Trust the publisher for a good signature
  (`tools/sign_plugin.ps1`). A change to a file needs a new review. A plugin command has the dry run and the checks
  of a rule; columns, previews and sidebar sections can't run commands. `:plugin new` makes a sample.
- **Portable mode.** `:portable on` (or Settings > Start-up) puts the file `Conqueror.portable` next to
  `Conqueror.exe` and copies the state to `ConquerorData`. At the next start, Conqueror and its helpers keep all
  state there and write nothing to the registry or to `%LOCALAPPDATA%`. The default file manager setting is not
  available in portable mode. See `docs/plans/m14-workspaces.md`.

## macOS preview

Use macOS 14 or later, the Xcode command line tools, CMake 3.24 or later and Bare in `../Bare`.
The default build downloads the pinned versions of SDL, stb, ripgrep and the 7-Zip source.
Run these commands from the Conqueror folder on a Mac.

```sh
cmake -S . -B build-mac -DCMAKE_BUILD_TYPE=Release -DCMAKE_OSX_ARCHITECTURES="x86_64;arm64"
cmake --build build-mac -j 4
ctest --test-dir build-mac --output-on-failure
cmake --build build-mac --target mac_dmg
open build-mac/Conqueror.app
```

The app uses Bare on Metal. The native window works on a VM without Metal.
Use `CONQUEROR_NATIVE=1 build-mac/Conqueror.app/Contents/MacOS/Conqueror "$folder"` to select the native window for one run.
Use `:appearance normal` or `:appearance liquid` and restart to save the choice.

Both windows support tabs, history, a path or command on Enter, folder refresh, name search and file selection.
The native window also has the menu bar, drag and drop, file promises, Quick Look thumbnails and file actions.
Use Command+T for a tab, Command+L for the address and Command+F for search.
Use the Edit menu to search inside files with the text in the search field.
The Tools menu creates ZIP and 7z archives. The File menu tests them.
Install mpv or VLC 3 separately for Play. Double-click uses the default app.

The preview shares the command table and part of the file interface. It has its own tab model.
It does not yet load Windows sessions, settings or saved views. The other Windows workspaces, archive browsing,
transfer queue, Undo, and most commands still need a port. Large folder reads and copies can block the window.

For the core tests alone, configure a separate build with `-DCONQUEROR_CORE_ONLY=ON`. It does not need Bare.
The APFS test creates and detaches two temporary disk images. Run it as a regular user to test denied access.
The Git timeline and visualizer tests cover their portable parts. The Windows service and feed checks still run on Windows.
For an app build without the bundled tools or the DMG target, set `-DCONQUEROR_MAC_HELPERS=OFF`.

The default DMG uses an ad hoc app signature for local tests. It is not a public release.
For a release, set `DEVELOPER_ID_APPLICATION` to a signing identity and `NOTARY_PROFILE` to a Keychain profile
before the `mac_dmg` step. The script signs the helpers and the app, signs the disk image, submits it to Apple,
and staples and checks the ticket. Use Xcode with `notarytool` and `stapler` for this step.
The optional `-DCONQUEROR_UPDATE_URL=https://example.invalid/version.json` shows the format for a release feed.
Replace the example URL with a real HTTPS endpoint that returns `{"version":"0.2.1"}`.
Only the Check for updates command reads it. The app does not download or install a release.

## Linux

Conqueror for Linux has the features of the Windows version, with the exceptions in the list below. It runs in X11 and in Wayland.
It needs a Vulkan driver (Mesa has one for each common card, and `lavapipe` for a computer without one) and glibc 2.34 or later.

| System | Package |
|---|---|
| Debian 12 and 13, Ubuntu 22.04 and later, Linux Mint | `conqueror_<version>_amd64.deb` |
| Fedora, openSUSE, Rocky Linux 9 | `conqueror-<version>-1.x86_64.rpm` |
| Arch Linux | `conqueror-<version>-1-x86_64.pkg.tar.zst` |
| Void, Gentoo and other systems with glibc | `conqueror-<version>-linux-x86_64.tar.gz`, or the AppImage |
| Alpine Linux (musl) | `conqueror-<version>-linux-x86_64-musl.tar.gz` |

The same packages are there for arm64 (`arm64`, `aarch64`), but not for Alpine. For the `.tar.gz`, unpack the file where the program
stays, and run `install.sh` in the folder. It needs `libvulkan` and, in X11, `libX11`, `libXext`, `libXcursor`, `libXi`, `libXrandr` and
`libXfixes`. A desktop has them. `install.sh` adds the menu entry and the command `conqueror`. `install.sh remove` removes them.
The other packages install the command `conqueror [folder or file]`.

Some features use a program or a library of the system. Without it, only that feature is missing, and a message names it.

| Feature | Program or library |
|---|---|
| Conqueror Player | `libmpv.so.2` (mpv 0.35 or later). Ubuntu 22.04 and Rocky Linux 9 do not have it. There, Play uses the program `mpv` |
| Video editor, posters | `ffmpeg` and `ffprobe` |
| Git | `git` |
| Downloads | `aria2c`, `yt-dlp` |
| Change files as administrator | `pkexec` (not in the AppImage) |
| Use a large copy right away | `fuse3` (`fusermount3`) and `/dev/fuse`. Without them, the copy is an ordinary copy |
| Saved passwords | a Secret Service, for example GNOME Keyring (tested) or KDE Wallet (not tested) |

Differences from Windows:

- There are no preview handlers of other programs, no shell menu, no previous versions, no cloud marks and no VLC.
- The Open and Save dialogs of other apps stay as they are.
- Properties shows the permissions, and "Open with" is a sheet of Conqueror.
- Windows shares (`smb://`) and phones through MTP: mount them with the system. Then they are in the sidebar. SFTP, FTP, WebDAV, S3 and
  ADB are the same as on Windows.
- A hidden item has a dot before its name. A delete goes to the trash of the desktop.
- Orca and other screen readers read the window through AT-SPI.

The settings are in `~/.local/state/conqueror`, and `CONQUEROR_STATE_DIR` changes the folder. The full list of decisions, tests and gaps
is in [the Linux log](docs/notes/linux-log.md).

To build it, you need GCC or Clang, CMake 3.24 or later, Ninja, Python 3, Cargo, Go and the development files of X11 and Wayland that
SDL 3 uses. `packaging/linux/Containerfile` has the list for Ubuntu.

```sh
cmake -S . -B build-linux -G Ninja -DCMAKE_BUILD_TYPE=Release
ninja -C build-linux
ctest --test-dir build-linux -j 8 --output-on-failure
build-linux/bin/Conqueror ~/Documents
```

`packaging/linux/all.sh <parent folder> <output folder>` makes all packages in containers (podman). `tools/linux/test_distros.sh` installs
each package on its systems, makes a picture of the window and removes the package.

## Build

You need CMake 3.24 or later, and either Visual Studio 2022 (MSVC) or MinGW-w64 GCC with Ninja. Bare is
expected next to this folder; otherwise pass `-DBARE_DIR=<path>`. SDL3 is fetched by Bare's build.

```powershell
cmake -S . -B build-msvc -G "Visual Studio 17 2022" -A x64
cmake --build build-msvc --config Release
build-msvc\bin\Release\Conqueror.exe [folder or file]
```

```powershell
cmake -S . -B build-gcc -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build-gcc
build-gcc\bin\Conqueror.exe
```

Both compilers build warning-free at `/W4` and `-Wall -Wextra -Wpedantic -Wshadow`.

The MSVC build also fetches the 7-Zip 26.06 source and builds `7z.dll` with 7-Zip's own makefiles. The Visual
Studio C++ tools give `nmake` and `ml64` for this. The first build of `7z.dll` takes some minutes. The source and
the built `7z.dll` stay in `.deps\7zip-26.06` (`SPLORER_DEPS_CACHE`), which all build folders share, so a new build
folder downloads and builds 7-Zip again only when you remove that folder. Use `-DSPLORER_ARCHIVES=OFF` to build
without the archive engine (the default with GCC).

The video editor (`:edit`) runs `ffmpeg.exe` and `ffprobe.exe`. The first configure downloads one LGPL ffmpeg
build by BtbN FFmpeg-Builds (a 171 MB zip, about 390 MB when extracted), at a fixed release, checked against its
SHA-256 (see `cmake/vedit.cmake`). The files stay in `.deps\ffmpeg-n8.1.3-lgpl` (`SPLORER_DEPS_CACHE`), which all
build folders share. The build copies the two programs (about 128 MB each) next to `Conqueror.exe`. Use
`-DSPLORER_FFMPEG_DIR=<folder>` to use a different build (a folder with `bin\ffmpeg.exe`, `bin\ffprobe.exe` and
`LICENSE.txt`). Use `-DSPLORER_SHIP_FFMPEG=OFF` to download nothing and ship no ffmpeg. Without the bundled
programs, Conqueror uses `CONQUEROR_FFMPEG`, or else an ffmpeg on PATH.

An export that encodes again makes H.264, HEVC or AV1. It uses the encoders of the graphics card (NVIDIA NVENC,
Intel Quick Sync, AMD AMF, Direct3D 12, Media Foundation) that pass a short test encode, and it uses a processor
encoder when they fail. See `docs/notes/video-editor.md`, section "Hardware export".

The download manager (`:download`, the Downloads tab) runs `aria2c.exe` for files, torrents and magnet links, and
`yt-dlp.exe` for video pages. The build does not ship them. `ConquerorRemote.exe` finds them through
`CONQUEROR_ARIA2` and `CONQUEROR_YTDLP`, next to itself (also in a `tools` folder), in the WinGet links folder, or on
PATH. The Downloads tab offers to install a missing program with winget (`aria2.aria2`, `yt-dlp.yt-dlp`). The list
of downloads is in `%LOCALAPPDATA%\Conqueror\downloads` (`CONQUEROR_DL_DIR` changes it). See
`docs/plans/m12-downloads.md`.

Three tools show in place of the folder view of a tab. `:compare FOLDER` compares the folder of the tab with
another folder (with no folder, it compares the two panes of split view). It shows what a sync copies and deletes,
and you can change the action of each item. A sync moves the items that it replaces or deletes to the Recycle Bin
first, and one Ctrl+Z undoes all of it. `:duplicates` finds the files with the same bytes, and `:diskmap` opens Tree.
See `docs/plans/m14-compare.md`.

### Tree view

Open a local folder or drive and choose **View > Tree**, select **Tree** beside **Thumbnails** in
the background menu, or enter `:view tree`. Each rectangle represents logical file size. Folder
headers show totals. The drive meter reports free space separately. Select a file type to highlight
it and see its count and size. Select it again to clear the filter. **Files** lists the current
branch by size, largest first, with the same filter.

- Right-click a file tile, folder header or Files row for actions. Drag a tile or folder header
  onto a destination folder, including its contents. Ctrl-drag copies and right-drag offers a menu.
  Ctrl+C/X/V, F2, Delete, Alt+Enter and Shift+F10 use the selected item. Paste on a file targets
  its parent folder. File operations act on one item at a time. Combined tiles have no file actions.
- Hover or select a tile to see its size, share and path. Double-click or press Enter to zoom
  into a folder or a file's parent. Arrow keys move the selection. Ctrl+Enter shows it in the tab.
- Backspace goes up, Home resets zoom, F5 rescans and Esc closes Tree. Use the level controls
  to adjust detail. Toggle **Labels** in a wide window.
- The background scan skips directory junctions and symbolic links. Each named file contributes
  its logical length, so hard links, compression and cloud files can make totals differ from disk
  space used. A partial scan flags unreadable items. The view retains up to 750,000 entries and
  24 levels, combining deeper or excess items in totals. Up to 12,000 tiles are drawn per view.
  Zoom into a folder for more detail. Combined items are excluded from the individual file list.

### The icon

The app icons are SVG files in `res/icon/`: `graphite.svg`, `amber.svg` and `teal.svg`. Graphite is the icon of
the program file. Settings > Appearance > App icon (or `:icon amber`) puts another icon on the window, in the
taskbar and in the sidebar. Shortcuts to Conqueror keep the graphite icon.

To change the artwork, edit the SVG files, then run `python tools/make_icon.py` and configure again. The script
needs Pillow, and `rsvg-convert` or ImageMagick to draw the SVG files. It writes `res/Conqueror.ico`,
`res/Conqueror-amber.ico` and `res/Conqueror-teal.ico` (in the repository), and `res/brand.png`,
`res/brand-amber.png` and `res/brand-teal.png` (made locally, drawn beside the wordmark). In a clean checkout,
the wordmark uses a glyph until the script makes the `.png` files.

### The installer

```powershell
tools\make_installer.ps1
```

This builds the Release app with MSVC and packs it with CPack and NSIS 3 into
`build-msvc\Conqueror-<version>-setup.exe`. You need [NSIS](https://nsis.sourceforge.io)
installed. It ships ripgrep: CMake fetches ripgrep's pinned Windows release and checks its SHA-256 (see
`CMakeLists.txt`). Pass `-Rg <path to rg.exe>` to ship another one, with its license files next to it as in
ripgrep's release zip, or configure with `-DSPLORER_SHIP_RG=OFF` to leave it out. It also ships `ffmpeg.exe` and
`ffprobe.exe` with `licenses\ffmpeg` (see the build section above). With ffmpeg and libmpv, the setup is about
120 MB.

- **Per user:** no administrator rights (only the opt-in goz service asks for one). It installs to
  `%LOCALAPPDATA%\Programs\Conqueror` and writes registry entries under HKCU only, including an entry in
  Settings > Apps > Installed apps.
- **Pages:** Welcome, License (shown, not to accept), Options (Conqueror Player on, *Fast search service (goz)*
  off, *Open archives with Conqueror* off, Start menu shortcut on, desktop shortcut off), Folder, Install, then
  Finish with *Open Conqueror*.
- **Fast search service (goz)**, opt-in: setup puts goz's `gozd.exe` in `goz\` and runs `gozd install`, which
  asks for an administrator, copies itself to `C:\Program Files\goz` and registers the `goz` service. If you
  say no, Conqueror walks folders as before. An update keeps the option on while the service is installed, and
  doesn't ask again for the same goz version. A silent setup never asks. The uninstaller asks whether to remove
  the service too (silent: it keeps it). CMake downloads goz's pinned release and checks its SHA-256
  (`cmake/packaging.cmake`, cached in `.deps`); `-DSPLORER_GOZ=OFF` leaves the option out.
- **Archive associations:** *Open archives with Conqueror* adds the `Conqueror.Archive` type to
  `OpenWithProgids` of `.zip`, `.7z`, `.rar`, `.tar`, `.gz`, `.tgz`, `.bz2`, `.xz`, `.zst` and `.cab` under
  `HKCU\Software\Classes`. Your default apps don't change. An update without the option, and the uninstaller,
  remove these entries.
- **Contents:** the app, `vcruntime140.dll` (a clean Windows lacks it), the license, and the notices for
  Bare, SDL3, stb, Inter, JetBrains Mono, tree-sitter, each tree-sitter grammar and PCRE2 in `licenses\`.
- **Checks:** it stops on 32-bit Windows, on Windows older than 10, and on "N" editions without the Media
  Feature Pack. It also won't update or uninstall while Conqueror is open.
- **Updates** go into the folder of the last install. An update first runs the earlier version's uninstaller in
  place, so files that only the earlier version shipped go too. Files you put in the folder stay.
- **Uninstalling** deletes only the files the installer copied, then the folder if nothing else is in it.
- **Silent use:** `/S`, and `/D=<folder>` (last) for the folder. The uninstaller takes `/S` too.
- **Signing**, opt-in: configure with `-DSPLORER_SIGN_SHA1=<thumbprint>`, the thumbprint of a code-signing
  certificate in the Windows certificate store. CPack then signs Conqueror's own programs, and NSIS signs the
  setup and its uninstaller, with `signtool` from the Windows SDK. `-DSPLORER_SIGN_TIMESTAMP=<url>` sets the time
  stamp server (default `http://timestamp.digicert.com`). No password goes on a command line.

The wizard is `cmake/NSIS.template.in`, which replaces CPack's own all-users template. Its pictures are drawn
from the app icon by `tools/make_installer_art.py` when CMake configures (needs Pillow); without Pillow it
uses NSIS's own pictures.

## Tests and measurements

```powershell
ctest --test-dir build-msvc -C Release
```

- **`test_addr`** checks the address bar rules: paths, quoting, `%VARS%`, commands, `>`, programs,
  protocols, UNC folders and suggestions.
- **`test_fs`** checks directory loading: empty and invalid folders, natural order, re-sorting, hidden
  items, identity across renames, change watching, and releasing a listing while it loads.
- **`test_search`** checks the query syntax, its errors and ranking, and the search walker: nested results with
  their folders, filters and paths, hidden items, sorting all results, invalid roots and prompt cancellation.
  With rg.exe found (the build puts it beside the tests; `CONQUEROR_RG` names another), it also checks content
  search: snippets and line numbers, hidden and binary files, names with glob characters, UTF-16 text, online-only
  files left out until asked, long lines, regex errors, a pattern that looks like a flag, and stopping rg.
  Without rg.exe (`-DSPLORER_SHIP_RG=OFF`) those checks are skipped.
- **`test_watch`** checks watch history: checkpoints across a restart, a rename, a replaced file, session
  order, Mark watched, Clear progress, Clear playback history and private playback.
- **`test_media`** checks video lengths read from the property system, caching and invalidation, dropped
  scrolled-away requests, Clear thumbnails, and (with `CONQUEROR_TEST_VIDEO` set and ffmpeg available) an FFmpeg
  fallback poster.
- **`test_player`** follows a fake mpv pipe: checkpoints on pause, seek, end, crash and quit, playlists, private
  playback and finding mpv/VLC. With `CONQUEROR_TEST_VIDEO` and the players installed it also plays for real in
  mpv and VLC (Conqueror Player and the VLC helper), kills and closes them, and checks resume after a rename and
  a restart.
- **`test_db`** checks saved state: first open and migrations, settings across a reopen, queued jobs, and
  damaged, read-only and newer files.
- **`test_plat`** checks the platform layer through its interface only: Unicode names, long paths, hard
  links, junctions, a denied folder, a missing path, the watcher, threads, a process with a pipe, the
  environment, dates and icons.
- **`test_commands`** checks the `:` commands: `:edit` next to a folder named `edit` and an `edit.exe` on PATH,
  subcommands and typed arguments, quoting, `;` and line breaks, placeholders and their errors, completion, and
  dangerous text that typing and completion must never run.
- **`test_edlibs`** checks that each tree-sitter grammar loads, that each query compiles, that a sample of each
  language parses, and PCRE2 with UTF-8.
- **`test_edfile`** checks the classification of text files, the round trip of each encoding and line ending,
  the mixed line endings with edits and undo, the save after an edit, each failure of a save (target deleted,
  read-only, folder denied, disk full, changed on disk) with a proof that the bytes stay, a crash test that kills
  a save at random points, the kept metadata, a symbolic link, the loader and the hex reader.
- **`test_eddiff`** checks the line diff: edge cases, the step limit and the time on 500,000 lines.
- **`test_edfixture`** makes the text fixture of `tools\make_text_fixture.ps1` in `%TEMP%`, loads each file,
  checks its encoding, BOM and line endings, saves it without a change and compares the bytes.
- **`test_edwatch`** checks the file watch: a write, a new time, a rename, a move, a delete, a file that comes
  back, folders that are polled, and a fast stop.
- **`test_edbig`** checks the large-file reader on a generated 40 MB file: the line count, random lines, a line of
  1 MB, UTF-16, find, copy, cancel and the close time.
- **`test_edsearch`** checks regular expressions (literal text, case, whole word, groups, limits), the folder
  search counts and its skip reasons, cancel, and the folder replace (the bytes outside the matches stay, a
  replacement that is not valid fails the file, and the files that are open with changes are skipped).
- **`test_edsyntax`** checks the syntax tokens of each language, edits against a new parse, the time budget and
  the symbols.
- **`check_plat`** fails when a file outside `src/plat/` includes a Windows header.
- All of them run in disposable folders under `%TEMP%`.

`tools\make_fixture.ps1` makes a folder of 100,000 files with mixed names, plus empty and nested folders,
for trying large listings. `bench_fs <folder>` times loading one, and `bench_fs <folder> <runs> <query>` times a
search of it. `tools\make_media_fixture.ps1 -Path <folder> [-Ffmpeg <ffmpeg.exe>]` makes the video fixture
(5 s, 61 s and 5 min 30 s clips in mp4, mkv and webm, non-Latin names, broken files, a 10-level nested clip and
`expected.json`) for the media tests.

Measured on the development PC with a warm cache, 100,000 files on an SSD and a 120 Hz display:

- **Loading:** first rows at 90 ms, everything sorted in 105–119 ms (`bench_fs`).
- **Searching** the same 100,000 files: complete in 128–182 ms, whether there are no matches, 10,000 or 20,000.
- **Live frames** (`CONQUEROR_FRAMETIMES=<file>`):
  - The UI pass takes about 1.1 ms typically, at most 1.6 ms while flinging through the list.
  - Selecting all 100,000 items and jumping End and Home stays under 3.4 ms.
  - Frames keep pace with the display. The worst interval after startup was one 24 ms frame while reloading the 100,000 files on Back.
  - File types (name and icon) resolve on a worker, so a slow shell handler never stalls a frame.

These are development numbers, not the spec's reference-PC results.

For checking visuals, Bare's `BARE_CAPTURE`, `BARE_RECORD` and `BARE_EVENTS` (mouse, wheel, keys and
typed text, by frame) work here too. In `text`, a backslash before a `;` types the `;`. `CONQUEROR_APPEARANCE` picks the look for a run: `liquid` or
`normal`, plus `dark` or `light`.

## Layout

| Path | What |
|---|---|
| `src/fs.c` | Directory listings and searches (names, and contents through rg.exe): worker threads, batches, sort keys, change watching |
| `src/query.c` | Search queries: parsing, filters, wildcards, regular expressions, ranking |
| `src/addr.c` | Address bar: classify what was typed, suggest, run or open it |
| `src/cmd.c` | The command registry: parse, complete and check `:` commands, help, placeholders (it runs nothing) |
| `src/ui_commands.c` | Every command of the app and what it does (`ui_cmd`); menus, toolbar and palette call it |
| `src/ui_cmdline.c` | The `:` dropdown in the address bar, Ctrl+R history and the review of several commands |
| `src/ui_progline.c` | The dropdown for a program line in the address bar: programs, options, subcommands, files; reads help texts on a worker |
| `src/cliargs.c` | Options and subcommands from a help text, and the word at the end of a program line (it runs nothing) |
| `src/plat/` | The platform layer: all Windows code (`src/plat/win/`); see `docs/notes/platform-layer.md` |
| `src/util.c` | UTF-16 and UTF-8 conversion, paths, sizes and dates |
| `src/shell.c` | Shell icons and type names, known folders, drives, theme settings, clipboard |
| `src/tabs.c` | Tabs, history, the filtered view, search, selection |
| `src/look.c` | The two appearances' colours, glass and motion; shared buttons |
| `src/ui_chrome.c` | Tabs, window buttons, tool bar (Normal) and folder header (Liquid), address field |
| `src/ui_side.c` | Navigation pane |
| `src/icons.c` | Conqueror's folder, drive and place icons, and the icons people give folders |
| `src/ui_icons.c` | The Change icon sheet: colours, emblems, a picture of your own |
| `src/ui_files.c` | Folder states, details, thumbnails, Home and This PC |
| `src/ops.c` | File operations: name checks, New folder, Rename, Delete through the shell (IFileOperation) |
| `src/ui_panels.c` | Main panel, dock and command bar, menus, preview, overlays |
| `src/ui_ops.c` | The New folder, Rename and Delete sheets, and their toasts |
| `src/arc.c`, `src/arc/` | Archive jobs: the host API, and the ConquerorArc.exe worker with 7z.dll |
| `src/arcview.c` | Archives as folders: one listing for each archive, shared by its tabs, and the paths inside it |
| `src/ui_arc.c` | Archive sheets (extract, password, conflict, Quick ZIP and Quick 7z) and archive jobs in the transfer panel |
| `cmake/packaging.cmake`, `cmake/NSIS.template.in` | The installer: what it installs, and its wizard |

Windows paths stay UTF-16 (wide Win32 APIs) and become UTF-8 only at the Bare UI boundary.

## Licence

AGPL-3.0-or-later; see [LICENSE](LICENSE). Third-party components are listed in
[THIRD_PARTIES.md](THIRD_PARTIES.md).
