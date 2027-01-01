# Features in detail

This note describes the Windows app, area by area. [README.md](../../README.md) has the short list.

Contents:

1. [Appearances](#appearances)
2. [Folders, tabs and selection](#folders-tabs-and-selection)
3. [Views and the preview pane](#views-and-the-preview-pane)
4. [Address bar and commands](#address-bar-and-commands)
5. [Menus, keyboard and command palette](#menus-keyboard-and-command-palette)
6. [Search](#search)
7. [File operations](#file-operations)
8. [Archives](#archives)
9. [Folder sizes and Tree view](#folder-sizes-and-tree-view)
10. [Videos and audio](#videos-and-audio)
11. [Code editor](#code-editor)
12. [Automation](#automation)
13. [Video editor and downloads](#video-editor-and-downloads)
14. [Compare and duplicates](#compare-and-duplicates)
15. [Default file manager](#default-file-manager)
16. [File picker and file dialogs](#file-picker-and-file-dialogs)
17. [Workspaces, plugins and portable mode](#workspaces-plugins-and-portable-mode)
18. [Saved state](#saved-state)

## Appearances

You change the appearance in the More menu of the dock, or with `:appearance`.

- **Liquid** is the default and has its own design.
  - Glass is only on things that float: the sidebar, the active tab, the navigation buttons, the search field, the
    window buttons, the dock, menus and sheets. It bends what is behind it at its edge.
  - The files have no frame. They are directly on the window, and they go below the header and the dock when you scroll.
  - The glass holds liquid. The level in the sidebar shows how full the current drive is: the accent colour,
    amber above 85% and red above 90%. When you go to a different drive, the level moves and makes waves. After that it
    is still. The dock fills while a copy or a move goes on. With Reduced motion, the level changes at once.
  - All text uses Inter, which is part of Bare. A name with characters that Inter does not have uses Segoe UI,
    Microsoft YaHei or Malgun Gothic. Examples are Cyrillic, Greek, CJK and Korean characters.
  - One fill in the accent colour tells "here": the current place in the sidebar and the selected rows.
  - Colour has a meaning: the accent, amber for a drive that is more than 85% full, and red for more than 90%.
    Each known folder has its own colour.
- **Normal** uses the layout of Windows 11 File Explorer.
- **Nexus** (`:appearance nexus`) has a dark workspace, a storage gauge, folder tiles, file cards and an Inspect
  pane.

*Settings > Appearance* also has the themes Compact, Ember, Ink and Paper. Compact is Liquid at a very small size: rows of
22 pixels, small text and controls, the path in place of the title, and no dock. Its commands are in the menus, the
shortcuts and the More button next to the search field. Ink is one plain sheet in one colour. The thin line under a
name shows its size next to the largest item of the folder, and the same line shows how full a drive is. The accent
colour shows only the selection and the place where you are. The processor draws the window, so Conqueror needs about
50 MB of memory ([memory.md](memory.md)). *Drawing* in the settings of a theme without glass does the same. On a PC with two graphics cards, Conqueror draws on
the fast one. *Graphics card* in Settings > Appearance changes this to the integrated one, from the next start (Windows). You can change the accent colour, the corners and
the row height, save the result as your own theme, and import or export a theme file. The format is in
[the Theme SDK](../theme-sdk/README.md).

Liquid and Normal follow the light or dark theme and the accent colour of Windows. You can also select a theme.
All three appearances respect reduced motion and high contrast. *Settings > Appearance > Motion* can also be
Full or Reduced. The glass of Liquid can be Frosted, Clear or Opaque. Opaque gives solid surfaces with no desktop
behind them.

**Home** in Liquid is a dashboard with these parts:

- The date, and what needs attention, for example a drive with little free space.
- One storage meter for the whole PC, divided into the share of each drive.
- The known folders, as a strip of tiles.
- The drives, as meters.
- The files that you opened recently, from the Recent list of Windows.

Home and This PC show the known folders and the drives with capacity bars.

**Repositories** on Home shows the Git repositories that you used last, in all appearances. There is no block when there is no
repository.

- A row shows the name, the branch, the path, the number of local changes, and the time of the last use or commit.
- A click opens the folder. A middle click opens it in a new tab.
- The right-click menu also has Git timeline, Open with Code, Find in folder and Remove from this list. Remove does not change
  the files, and Ctrl+Z brings the row back.
- Six rows show. *Show all* or `:repos` shows the rest. `:repos <name>` opens a repository.
- Conqueror finds the repositories from the folders that you open, your pins and the folders next to known repositories.
- For a repository on a network drive, the block shows the branch but not the number of changes.
- *Settings > Layout > Home > Repositories* hides the block. *Clear history* also clears the list.

### App icon

The app has three icons: graphite, amber and teal. Graphite is the icon of the program file. *Settings >
Appearance > App icon* (or `:icon amber`) puts a different icon on the window, the taskbar and the sidebar.
Shortcuts to Conqueror keep the graphite icon. [build.md](build.md#the-app-icon) tells how to change the artwork.

### Folder icons

Conqueror draws its own icons for folders, drives and places (`res/icons.pack`, made by
`tools/make_folder_icons.py`).

1. Right-click one or more folders, or the empty space of a folder.
2. Choose *Change icon…*, or type `:icon`.
3. Choose one of 15 colours and one of more than 100 emblems, or choose your own picture. On Windows, the page
   *Windows icons* has about 700 icons that come with Windows. The search finds them by name or number.

A picture can be PNG, ICO, JPEG, BMP, GIF, WebP or TIFF. Conqueror keeps a copy of the picture in its state
folder. *Use the standard icon* removes the icon of the folder. Only Conqueror shows these icons. The folder
does not change, so File Explorer shows the standard icon. A folder that you rename in Conqueror keeps its icon.

**Settings > Appearance > Folder icons** has three styles. Colorful (the default) gives each known folder its own
colour. It shows small icons (32 px or less) as coloured tiles with a large white emblem. Classic shows blue
folders with the emblem pressed into the front, at every size. Windows (only on Windows) gives folders, drives and
places the icons of Windows. An icon that you set for a folder stays the same in each style.

## Folders, tabs and selection

### Folders

- A worker thread reads the folder.
- The first rows of a large folder appear after 90 ms, and more rows arrive in batches. A small folder appears
  one time, already sorted.
- The order is natural ("file 2" comes before "file 10"), with folders first. You can sort by name, date, type or
  size.
- Hidden items show on request.
- The list updates when the folder changes. Many writes together cause one refresh.
- Each state has its own screen and recovery action: loading, empty, not found, access denied, drive not ready,
  and no filter matches.

### Tabs and history

- A tool (Library, Games, Clean, the Recycle Bin, Duplicate files) shows in the place of the folder of one tab. The tab has
  the name and the icon of the tool. Different tools can be open in different tabs. One tool can be in one tab only.
- Ctrl+click on Home, Library, This PC or the Recycle Bin in the sidebar opens it in a new tab. A middle click opens it
  behind the current tab, and so does "Open in new tab" in the right-click menu. The icon rail of Nexus does the same.
- In the command palette, Ctrl+Enter or Ctrl+click opens a place or a tool in a new tab.
- Downloads always has a tab of its own.
- Ctrl+T opens a tab, Ctrl+W closes it, and Ctrl+Shift+T opens a closed tab again.
- Ctrl+Tab and Ctrl+1 to Ctrl+9 change the tab. In split view, they change the tab of the pane with the focus.
- **Move tab to a new window** in Ctrl+K moves the history, layout and view of the tab to a second window. You can
  also drag tabs between windows.
- Drag files to a tab and hold them there for 0.6 seconds: the tab opens, and you can drop the files on a folder in it.
  This also opens Home, This PC, the Editor and Downloads. A drop on the tab of a folder puts the files in that folder.
- Back, Forward and Up are Alt+Left, Alt+Right, Alt+Up and Backspace. Up selects the folder that you came from.
  Back restores the focus and the scroll position.

### Selection

- Click, Ctrl+click and Shift+click.
- Arrow keys, Page Up, Page Down, Home and End, with Shift and Ctrl.
- Space, Ctrl+A and Esc.
- Type the start of a name to select it.
- Ctrl+Shift+C copies paths.

### Split view

The file area holds up to four panes, side by side and above each other. Each pane has its own tabs, folder, history, view
and selection.

- **Drag a tab to an edge** of the file area or of a pane: left, right, top or bottom. A colored area shows where the new pane
  goes. Esc stops the drag. A drop on the tab bar or in the middle of another pane puts the tab into that pane.
- Hold Ctrl when you release the tab to copy it. The copy has the same folder and history.
- A tab that you release in the middle of its own pane, or out of the window, opens a new window.
- **Split view** (Ctrl+\, the View menu or the command palette) opens a second pane at the right. With two or more panes,
  it puts all tabs into the pane with the focus. Alt+Shift and an arrow opens a pane at that side.
- Drag the edge between two panes to change their sizes. Double-click it to make them equal.
- A click in a pane gives it the focus. F6 goes to the next pane, and Alt+1 to Alt+4 go to a pane. The small map in the
  title bar also shows the panes: the colored one has the focus, and a click goes to a pane. The address bar, keys and
  commands act on the pane with the focus.
- A pane closes with its last tab, and the others take its space. Ctrl+Shift+W closes the pane with all its tabs, and
  Ctrl+Shift+T opens them again.
- **The other pane** is the pane that had the focus before this one. *Copy to the other pane* and *Move to the other pane*
  show where the items go and ask first. *Move the tab to the other pane* (`:pane tab`) moves the tab.
- A drag of files from one pane into another works as each drop does.
- The panes, their tabs and their sizes come back after a restart. A workspace keeps them too.

A window holds 24 tabs in all its panes. A pane is not smaller than 200 × 140 pixels. Tools such as Clean and Disks, and the
editors, use the whole file area.

## Views and the preview pane

The layouts include Details (with columns that you can resize and sort), List and Thumbnails. Details can show a
Length column for videos.

The preview pane (Alt+P) shows a picture or the large icon, metadata and the start of a text file. Document
previews work on Windows x64:

| Type | Preview |
|---|---|
| PDF | One page, with buttons for the other pages |
| PPTX, PPTM, PPSX, PPSM, ODP | A saved cover picture or a text excerpt |
| PPT, PPS | The Windows thumbnail provider, when one is available |
| DOCX, XLSX, ODT, ODS | A text excerpt. A spreadsheet can show stored strings out of cell order. |

These files show a picture as a thumbnail, in the preview pane, in the Details pane and in Quick look:

| Type | Extensions | Picture |
|---|---|---|
| Camera RAW | CR2, CR3, CRW, NEF, NRW, ARW, SR2, DNG, ORF, RW2, RAF, PEF, SRW, 3FR, FFF, ERF, KDC, DCR, MRW, RWL, X3F, IIQ, MEF, MOS, GPR and more | The picture that the camera saved in the file, the right way up. Old cameras saved a small one |
| Drawings of programs | PSD, PSB, XCF, KRA, ORA, ASE, Sketch, Figma, XD, Procreate, Affinity, AI, EPS, INDD, CDR | The layers together, or the picture that the program saved |
| Other pictures | JXL, JP2, EXR, HDR, DDS, QOI, SVG, SVGZ, TGA, PCX, PNM, SGI, DPX, FITS, XBM, XPM, ICNS, CUR and more | The picture |
| 3D models | STL, OBJ, PLY, OFF, GLB, GLTF, 3MF, GCODE | A view of the model |
| 3D and CAD projects | BLEND, SKP, DWG, RVT, SLDPRT, FCSTD, F3D | The picture that the program saved |
| Books and comics | EPUB, MOBI, AZW, AZW3, FB2, CBZ, CBT | The cover |
| Fonts | TTF, OTF, TTC, WOFF | An example of the letters |
| Others | Pages, Numbers, Keynote, MSCZ, APK, IPA | The preview or the icon in the file |

PDF, Office and OpenDocument files show their first page or saved cover as a thumbnail, when they have one.
A helper process reads these files, because a file can be damaged or unsafe. Conqueror keeps the pictures in its state folder, 400 MB at most.
When a file has no picture that Conqueror can read, it shows the thumbnail of Windows, the text or the icon. There is no picture
for CBR, CB7, WOFF2, FBX, STEP and DJVU, for a compressed BLEND file, or for a RAW file without a saved picture when Windows has no RAW codec.

The preview pane and the Details pane (Alt+Shift+P) also show the facts of a file. Quick look shows the short ones in its last line.

| Type | Facts |
|---|---|
| PDF, Word, OpenDocument text | Pages, words, page size (PDF), title, author, and if the document needs a password |
| Presentation, spreadsheet | Slides or sheets, title, author |
| Picture | Dimensions, date taken, camera, lens, exposure |
| Video | Length, dimensions, frame rate, format, bit rate |
| Song | Title, artist, album, year, genre, length, bit rate, sample rate, channels |
| ZIP, TAR | Files, and the size when extracted |
| Text | Lines, and words for TXT and Markdown |
| Program, font, shortcut | Version and company, font name, target |
| Folder | Size, files and folders, when the folder size is known |

The pages and words of a Word file are the numbers that the last program saved in it. Conqueror doesn't count them.
On Linux, the camera, lens, exposure, frame rate and bit rate don't show.
A file that is only online shows no facts except its dates, because a read would download it.

If Conqueror cannot make a preview, the icon stays. Press Enter or double-click to open the document in the
default app of Windows. [code-editor.md](code-editor.md) describes text files in the pane.

## Address bar and commands

### Address bar

Press Ctrl+L, Alt+D or F4, or click the title (Liquid) or the current folder in the breadcrumb. The address bar
works as the one in File Explorer does.
In Clean, the Editor, Downloads and the other full views, the field shows above the view. In a document, Ctrl+L selects the line.

- A folder path or a file path opens it.
- `cmd`, `cmd /k …`, `cmd /c …` and `>command` run in the current folder.
- Conqueror finds programs with arguments through App Paths and then PATH. It never searches the current folder.
- Protocols such as `ms-settings:` and `shell:` targets open.
- A path that does not exist never runs. You get Search and Run in Command Prompt as choices.
- A command of more than one line that you paste asks before it runs.
- Text that you type and suggestions that you select with the arrows never run anything.

### Commands

All menu, toolbar and palette actions are commands in one registry (`src/ui_commands.c`, `ui_cmd`). Each command has a name, an optional
subcommand, typed arguments, help, and a mark when it changes files. [commands.md](commands.md) lists them all.

- **Type `:`** in the address bar to type a command, for example `:view list`, `:sort date descending`,
  `:copy "D:\Backup" {sel}` or `:go Projects`. A badge shows *Command*. A `:` command is never a path or a
  program, because Windows does not permit `:` in a name.
- **The dropdown** lists commands, then subcommands, then the values of the argument at the caret. These are
  choices, folders and files of the current folder (or of the folder that you typed), and a link from the
  clipboard. The first row shows the usage, or the error that Enter would give. An error keeps the text in the
  field.
- **Keys.** Tab puts the highlighted row (or the first row) into the field. Up and Down only move the highlight.
  Text, Tab and the arrows never run a command. Enter runs it.
- **`:help`** lists the commands. `:help <command>` shows the subcommands, the arguments and their values.
- **Ctrl+R** searches the commands that you ran before. Tab or Enter puts one in the field, and a second Enter
  runs it.
- **Placeholders** are `{sel}` (the selected items), `{dir}` (the current folder) and `{clip}` (the first line of
  the clipboard text). The dropdown shows the command with the values in place before you press Enter. Conqueror
  refuses a value with a quote (`"`), so a value cannot add a command.
- **Several commands** (separated by `;`, or pasted with line breaks) open a review sheet first. They run one
  after the other and stop at the first error. Each command that changes files still asks first.

## Menus, keyboard and command palette

Right-click an item, a selection, the empty space of a folder, a Home tile, a drive or a sidebar place.

- **Items:** Open, Open in new tab, Open file location (search results and recent files), Open with, Always open with
  (videos, songs and pictures), Cut, Copy,
  Rename, Delete, Copy as path, Open in Terminal, Properties.
- **Always open with** saves one app for each media extension, only in Conqueror. The first row of its list, Default, goes
  back to the player of Conqueror (or, for pictures, the default app of the system). Play, Resume and Continue watching
  always use the player of Conqueror, because only that player keeps the position.
- **Empty space:** View and Sort, New folder, Paste, Undo, Select all, Open in Terminal, Copy folder path,
  Properties.
- **Every menu** ends with *Show more options*. This is the menu of the Windows shell, with all that extensions
  add (for example Send to, Share and 7-Zip).
- **Menu keys:** Up, Down, Enter and Esc. Shift+F10 or the Menu key opens the menu at the item with the focus, or
  the menu of the folder when nothing is selected. Alt+Enter shows Properties.

You can use the app without a mouse:

- F6 (Shift+F6 back) moves the keys between the sidebar and the panes.
- In the sidebar, on Home, on This PC and in the Sort, View and More menus, the arrows move to the nearest item.
  Home and End go to the first and last item. Enter or Space opens the item, and Shift+F10 opens its menu. Esc
  leaves the sidebar.
- A ring shows where the keys are until you use the mouse.
- Tab moves through the buttons. Enter or Space presses the button with the focus. An arrow gives the keys back
  to the files.

**Ctrl+K** opens the command palette. It finds commands (with their shortcuts), places, drives and open tabs. A
typed path opens directly. The last row searches every folder and drive for the text.

[accessibility.md](accessibility.md) describes the accessibility design.

## Search

The search box (Ctrl+F) filters the current folder while you type. After a short pause, it searches the folder
and every folder below it. A search of the open folder reads the folders on a worker thread and uses no index of
its own, unless the index of all drives is on.

- **Results.** Shallow matches arrive first, and the first rows show in approximately 150 ms. Exact names rank
  first, then names that start with the query, then matches at the start of a word, then the rest. Equal ranks
  have the same order on each run. Click a column to sort all the results. The Type column changes to Folder and
  shows where each result is.
- **Scope and status.** The scope stays visible ("7 results in Documents and its subfolders"). The status also
  shows the folders that Conqueror could not read and skipped.
- **Index of all drives (Windows).** Settings > Search > *Index the names on all drives*, or `:index drives`. It is off until
  you turn it on. Conqueror then reads the names on all NTFS drives once. After that, a search by name of a whole drive needs less
  than 0.1 s. The index costs about 60 MB on the disk for 2 million names, and memory only while you search. Turning it off deletes it.
  Before each search, Conqueror asks Windows which folders changed, so new files are in the results. The index has only
  names. Size, date and permissions come from the disk. A query without a name (`size:>1gb`), a FAT32, exFAT or network drive, and
  most USB sticks still need a read of all folders.
- **Skipped items.** Search skips junctions and links. It skips hidden items unless *Hidden items* is on.
- **Keys.** Enter opens the selected result or the first one. Ctrl+Enter opens the folder of the result and
  selects it. Down moves into the results. Esc clears the box.
- **Back** restores a search: its text, mode and order, and the item that you had selected.
- **Examples.** When the box has the focus and is empty, a menu lists queries to try (`ext:pdf`, `size:>100mb`,
  `date:week`, a phrase, an exclusion, `folder:`, `regex:`). In Contents mode it lists ripgrep patterns. A click
  puts the example in the box.

### Query syntax

| Query | Meaning |
|---|---|
| words | All words must match |
| `"quoted phrases"` | The exact phrase |
| `-exclusions` | Leave out matches |
| `*` and `?` | Wildcards |
| `src\ui` | A path |
| `ext:jpg;png` | Extensions |
| `size:>10mb`, `size:1mb..5mb`, `size:empty` to `size:huge` | Size |
| `date:today`, `yesterday`, `week`, `month`, `year`, `2026-12-04`, ranges | Date |
| `folder:`, `file:` | Kind of item |
| `tag:work`, `label:red` | Tags and colour labels |
| `rating:5`, `rating:>=3`, `rating:1..2`, `rating:none`, `rating:` | The star rating of a photo or a song (`rating:` is any rating) |
| `regex:^img_\d+` | Regular expression |

Regular expressions support `.`, `[]`, `\d`, `\w`, `\s`, `*`, `+`, `?`, anchors and `|`. They do not support
groups.

### Search inside files

The page button at the end of the search box (it shows *Contents* when on) searches the text of every file in the
folder and below it. It uses [ripgrep](https://github.com/BurntSushi/ripgrep). The button is available when a
folder of the file system is open.

- **Text.** Conqueror matches the whole text as you typed it and ignores case. Start it with `regex:` for a
  regular expression in the syntax of ripgrep. The search starts after a pause of 300 ms.
- **Results.** Each file has one row, with the first line that matches below its name. The row marks the match and
  shows the line number and the number of other lines that match (up to 100). Long lines are cut around the match.
- **Documents.** The search also finds text in PDF, Word, Excel, PowerPoint and OpenDocument (odt, ods, odp) files. The
  row shows the page, the slide or the sheet of the first match. A Word or odt file has no page in the file, so its row shows
  the text only. The status line tells how many documents could not be read completely: damaged files, files with a
  password and very large files. A scan without text gives no result. Settings > Search turns this off.
- **Kept text.** The text of documents stays in `doctext.db` in the state folder (256 MB at most), so the next search is
  fast. It is not encrypted. Conqueror does not keep the text of files on removable drives or of files that Windows encrypts.
  Settings > Search turns this off and deletes the text. *Clear document text* in Clear history deletes it one time.
- **Skipped items.** Files that are only online (OneDrive and other cloud placeholders), so nothing downloads. The
  status line shows their count. Also junctions, links, binary files, and hidden items unless *Hidden items* is
  on. Search does not apply `.gitignore` files.
- **Online-only files.** Select *Search online-only files* on the No matches card, or *Search online-only
  files too* in Ctrl+K. Conqueror asks first, because a read downloads the files and they stay downloaded. Then
  it runs the same search with them. The choice applies to that one search only.
- **Errors.** A pattern that ripgrep refuses shows the reason, for example "unclosed group". Without ripgrep, the
  box says so.
- **rg.exe.** Conqueror looks at `%CONQUEROR_RG%`, then next to `Conqueror.exe`, then in the folders on `PATH`
  (never the current folder). The build and the installer put ripgrep 16.0.0 next to `Conqueror.exe`.
- **Cancel.** rg runs in a job object, so a new search, a closed tab or a quit stops it immediately. The list of
  files to skip is a temporary file that Windows deletes when it closes.

[ripgrep.md](ripgrep.md) has the technical detail, and [m23-document-search.md](../plans/m23-document-search.md) has the
design for documents.

### Search in This PC

- The search field in This PC searches all drives that are ready, by name. Results show their folder, and the status
  line shows the number of drives.
- Network drives are not included. Open a network drive to search it.
- With goz, each drive asks the index first. Conqueror walks only the drives that goz does not index (for example
  FAT32 and exFAT). Without goz, it walks all drives in turns, and the first results come early.

### Global search, the index and goz

- Ctrl+Shift+F searches the folders that you include. Open a folder and choose *Include in global search* from
  its background menu or from Ctrl+K. Conqueror saves the selection for each user.
- **Remove global search folder** in Ctrl+K removes a location, also one that is offline.
- A search from Home uses the same scope and shows the number of selected folders.
- Each root takes a turn, so shallow matches from all roots arrive early. Results show their folder. Missing
  folders and folders that Conqueror cannot read count as skipped.
- Global search keeps a filename index of the selected roots in SQLite, one for each user. It reads the roots
  directly while it builds or refreshes the index, and while indexing is paused. It checks the current permissions
  and metadata before it shows a result from the index.
- Ctrl+K has *Pause or resume local indexing*, *Rebuild local search index* and *Remove local search
  index*.

**goz.** Choose *Use the goz whole-drive index* in More to use an installed and running
[goz](https://github.com/mustafaahci/goz) service for folder searches. Until you change this option, it is on when
the goz service is installed (for example by the setup option *Fast search service (goz)*), and off if not.
Conqueror asks goz for up to 100 candidates first. It checks each candidate against the access of the current
user to its folders, and applies the full query to the live metadata. If the service is not available,
Conqueror reads the folders. It also reads them when goz has no item below the folder, because goz gives "no
matches" without an error for a drive that it does not index. It marks interrupted indexed results as incomplete. A new query cancels the old one.
[goz.md](goz.md) has the technical detail.

## File operations

The words of these messages are in [file-ops-wording.md](file-ops-wording.md).

- **New folder** (Ctrl+Shift+N, command bar or dock) asks for a name. It offers "New folder" (or "New folder (2)"
  if that name is taken) and then selects the new folder.
- **Rename** (F2) renames one item. It asks before it changes a file extension. A change of case only works.
- **Delete** (Delete) moves the selection to the Recycle Bin after it asks. Enter confirms. The toast has Undo
  (Ctrl+Z), which puts the items back if their names are free.
- **Delete permanently** (Shift+Delete) lists the names and needs a click. A delete uses the Windows shell, as File
  Explorer does. For an item that is too large for the Recycle Bin, Windows shows its own warning first.
  Conqueror never deletes a drive.
- **Name checks.** Conqueror explains a name that Windows refuses before anything happens: `\ / : * ? " < > |`,
  CON, NUL, COM1 and the other device names, `.`, `..`, a space or period at the end, or more than 255
  characters. It never replaces a name that is taken. An item that is open in another app, a read-only drive and
  a missing permission each tell what to do.
- **Result.** A toast tells what happened, with counts when only some items could be deleted. The selection drops
  items that are gone.

### Drag and drop

- You can drop files from File Explorer, the desktop or another app on a folder row or tile, on the list, on a
  pinned folder or on a drive in the sidebar.
- As in File Explorer, a drop moves on the same drive and copies to another drive. Ctrl copies and Shift moves.
  Alt (or Ctrl+Shift) makes shortcuts.
- Selected items drag the same way in the window. A label at the pointer tells what a drop would do. Esc cancels.
- Past the edge of the window, the drag continues as a Windows drag, so other apps take the items.
- A drop gets the same checks, name question, transfer panel and Undo as Paste.
- A drop on an `.exe`, `.com`, `.bat` or `.cmd` file opens that program with the file paths as arguments. The
  source files stay in place.

### Copy, cut, paste and move

- Copy and cut use the Windows Shell OLE data object, with Unicode paths and Shell identities where available.
  Conqueror flushes its clipboard data when it closes, so you can still paste copied files.
- **Fast copies (Windows).** Conqueror copies new files between local drives itself, with up to four threads. Many small files
  are ready about 2 to 14 times sooner (measured on one PC) than with the shell of Windows. The shell still does the items that need it: a name that is
  taken, links, encrypted files, files that are only in a cloud, saved web pages, network drives, and all moves.
  `CONQUEROR_COPY_ENGINE=shell` turns the fast copies off. See [m29-fast-copy.md](../plans/m29-fast-copy.md).
- **Transfer details.** A click on the transfer panel at the bottom right (or `:transfer details`) makes it larger. It shows the
  time left, the time of the end, a graph of the speed, the bytes, the files and the files that go now. This also works for a
  large copy that is ready at once, and after a restart of Conqueror. Linux shows the same. For the parts that the shell of
  Windows does, the speed isn't known. The result stays until you close it.
- A file inside a folder that can't be copied doesn't stop the others. The report names it.
- **A large copy is ready to use at once.** All its files are in the folder after a moment, with their names, sizes and
  dates, and any program can open them. A program waits only for the parts that it reads. The other bytes follow, also
  after you close Conqueror or restart the PC. The panel shows the progress and Stop. At the end only ordinary files are
  left. This applies to a copy without a conflict of 32 MB or 500 files from a removable or network drive, or of 2 GB or
  20,000 files from a fixed drive, to an NTFS drive. Settings > Files turns it off. See
  [m22-instant-files.md](../plans/m22-instant-files.md).
- **Seeds.** Shrink to seed (right-click menu, `:shrink`) removes the content of a file from the disk when the same content is in a
  copy, in an archive or on the internet. Name, size and dates stay. The content comes back when a program opens the file, and
  Conqueror compares each part with a checksum first. The view (`:seeds`) shows the sources and how safe each seed is.
  [seeds.md](seeds.md) has the details and the limits.
- In a folder, Paste can also save clipboard text as a UTF-8 file, or a screenshot as a PNG, with a name that you
  can edit.
- **Add to new folder** moves the selection into a folder that you name. Search results from several parents ask
  for the destination parent. Undo restores the items and removes the new folder if it is still empty.
- **Move to folder** and *Copy to folder* offer a pinned folder, a recent folder, the other pane, a typed path
  or the Windows folder picker. The sheet shows the selection and the destination before the transfer.
- **Open with Code** opens the current folder or selection in one VS Code window. *Locate Code* in Ctrl+K sets a
  different installation.
- **Share** (command bar, dock, context menu or palette) opens the Windows share sheet for the selected files,
  where this Windows has it. Windows cannot share a folder, so share the files in it.

[transfer-engine.md](transfer-engine.md) has the technical detail.

### Bulk rename

Press F2 with more than one item selected.

- A new name can use `#` for a number ("Trip ###" makes Trip 001, Trip 002). Without `#`, Conqueror adds " (1)"
  and " (2)".
- You can find and replace text, with match case and with or without the extension.
- You can change to lower case, UPPER CASE or Title Case.
- Each item shows the old and new name while you type. An item that cannot get its new name tells why: the name is
  taken, two items would get the same name, or Windows refuses it.
- Names that other items in the batch have now also work (a chain or a swap), through a temporary name.
- Conqueror never replaces a file. Undo restores all the names.

## Archives

Archive work needs the 7-Zip engine, which the MSVC build makes. An archive opens as a tab: double-click a
`.zip`, `.7z`, `.tar`, `.tar.gz`, `.rar` or other archive, or give its path on the command line. Folders in an
archive open as other folders do, and Back, Up and the breadcrumb work. The search box filters the current
archive folder. A double-click on a file extracts it to a temporary folder and opens it.

- **Extract all…** and *Extract selected…* ask for a destination (the folder of the archive plus its name). For
  a name that is there, the `Name already in use` question offers Replace, Skip, Keep both or Cancel, with "Apply
  to all".
- **Test integrity** reads every entry and shows a toast when the archive is intact.
- **Quick ZIP** and *Quick 7z* (command bar, context menu or palette) compress the selection next to it after a
  short review.
- **Compress…** opens a sheet with the output name, destination, format, preset, Method, Dictionary, thread limit,
  solid mode, split volumes, AES-256 encryption, encrypted file names, a summary with the estimated memory, and
  *Save preset…*. A preset never holds a password. Before it starts, the sheet checks that the selected items
  did not move or change after it opened.
- **Add files…**, paste (Ctrl+V) and drop add files to the archive folder. *Rename* (F2) and *Delete* (Del)
  change entries. Each change writes a new archive, tests it with the same password, and only then replaces the
  old one. If the archive changed on disk after Conqueror read it, Conqueror changes nothing.
- Selected entries drag out of an archive tab. A drop on a folder extracts them there. A drop on another app
  extracts them to a temporary folder when the app asks for the files.
- The preview pane shows text and picture entries from a temporary copy.
- An encrypted archive asks for its password. A 7z with encrypted names shows no names until the password is
  correct, and the names stay encrypted after a change. The password stays only in memory. Conqueror forgets it 30
  seconds after no tab shows the archive.
- Jobs show in the transfer panel with progress, Cancel and the result.

| Format | Open and extract | Create | Add, rename and delete | AES-256 encryption | Hide file names | Split volumes |
| --- | --- | --- | --- | --- | --- | --- |
| ZIP | Yes | Yes | Yes | Yes | No | Yes |
| 7z | Yes | Yes | Yes | Yes | Yes | Yes |
| tar.gz | Yes | Yes | No | No | No | No |
| RAR | Yes | No | No | No | No | No |

You can also change a plain `.tar`. Other formats that 7-Zip reads (for example `.cab`, `.iso` and `.xz`) only
open and extract. You cannot change a split archive (`.001`). A command that is not available is disabled, and its
tooltip gives the reason. [7zip.md](7zip.md) has the technical detail.

## Folder sizes and Tree view

### Folder sizes

Conqueror shows the size of each folder in the Size column, beside the name in List, and below the name on a
tile. It calculates the sizes of the visible folders in the background. It keeps them in `state.db` by volume and
folder ID, so a folder keeps its size after a rename or a move on the same volume.

- The size is the logical size: the sum of the file sizes from the folder listings. Conqueror opens no file, so
  online-only files do not download.
- Each hard link counts one time for each name.
- Conqueror does not follow or count junctions and symbolic links to folders.
- A folder with a subfolder that Conqueror cannot read shows `At least {size} ({count} folder skipped)`. Only a
  complete, empty folder shows `0 KB`.
- For network, removable and cloud folders, choose *Calculate now*.
- **Calculate now** and *Recalculate* are in the context menu, the More menu and the command palette.
- "Calculate folder sizes automatically" is in *Settings > Files*, the More menu and the palette.
- Sort by Size puts folders in the order of their totals. Folders without a total come after the others.
- Keep the pointer on a size for 500 ms, or the keyboard focus on a folder for 800 ms. You see the exact bytes,
  the counts, the calculation time and whether the total comes from the cache.
- A watcher marks a folder as changed when something below it changes, and Conqueror calculates it again.

Limits: a volume without file IDs keeps sizes for this run only. Conqueror calculates the sizes on an external
USB disk automatically if Windows reports it as a fixed drive. It cuts ReFS file IDs to 64 bits.

### Tree view

Open a local folder or drive and choose *View > Tree*, select *Tree* beside *Thumbnails* in the background
menu, or enter `:view tree` (also `:diskmap`). Each rectangle shows a logical file size. Folder headers show
totals. The drive meter shows the free space.

- Select a file type to highlight it and see its count and size. Select it again to clear the filter.
- **Files** lists the files of the current branch by size, largest first, with the same filter.
- Right-click a file tile, a folder header or a Files row for actions.
- Drag a tile or a folder header onto a destination folder, with its contents. Ctrl+drag copies, and a
  right-button drag opens a menu.
- Ctrl+C, Ctrl+X, Ctrl+V, F2, Delete, Alt+Enter and Shift+F10 use the selected item. Paste on a file targets its
  parent folder. File operations act on one item at a time. A combined tile has no file actions.
- Point at a tile or select it to see its size, share and path.
- Double-click or press Enter to zoom into a folder, or into the parent of a file. The arrow keys move the
  selection. Ctrl+Enter shows the item in the tab.
- Backspace goes up. Home resets the zoom. F5 scans again. Esc closes Tree.
- The level controls change the detail. *Labels* turns labels on or off in a wide window.

Limits:

- The background scan skips junctions and symbolic links.
- Each named file adds its logical length. Hard links, compression and cloud files can make totals differ from the
  disk space in use.
- A partial scan marks the items that it cannot read.
- The view keeps up to 750,000 entries and 24 levels, and combines deeper or extra items into totals.
- One view draws up to 12,000 tiles. Zoom into a folder for more detail.
- The list of files does not include combined items.

### Storage graph

- A row above the file list shows the used space over time, in a folder, a drive and This PC. Ctrl+Shift+U opens the large view.
- A drive has a line at its maximum. This PC adds the local drives. A folder has no maximum.
- The dashed part is an estimate from the dates of the files that are there now. The solid part is recorded by Conqueror.
- Conqueror calculates only the folder that is open. A network or cloud folder waits for Calculate.
- In a repository, the drop-down at the start of the row changes between the Git timeline and the storage graph. The choice stays for
  that repository. The Programmer profile starts with Git and the Power user profile with the storage graph. With both, Git is first.
- The large view has five forms (keys 1 to 5): Total, Folders (Drives in This PC), Types, Changes and Calendar.
- Drag over the graph to select a period. The figures and the lists then show only that period. The numbers mark the largest steps.
- The log has a row for each hour, day, week or month. A row opens to its folders and files. Ctrl+F finds a name.
- Click a folder or a drive in the list to open its own graph. Backspace goes back.
- The More menu has a storage limit with a message, notes, a daily record, Export a table (CSV), Copy a summary, Find space to clean and Show in Tree.
- Settings > Layout turns the row, the order in repositories and the estimate on or off. The Clear history sheet removes the record.

## Videos and audio

### Watch history

- Conqueror keeps how far you played each video, its length when known, and whether you watched it.
- It knows a video by its volume and file ID, so a video keeps its progress after a rename or a move on the same
  drive. It finds search results by path. A file that was replaced under the same name or ID (its size or
  modification time changed) starts again.
- Video rows show a short bar after the name. Thumbnails show a bar along the bottom of the picture, and a
  *Watched* mark after you play the video to the end. When the length is not known, "12 minutes in" shows.
- **Continue watching** in View or Ctrl+K shows videos that you did not finish.
- Home has the block **Continue watching**: poster, name, progress and time left. A click continues at the saved point in your player.
  The X on a card, or Delete, removes the video from Home and keeps the video and its position. It comes back after you play it again.
  Home does not show the block while **Private playback** is on. A video on a drive that is away does not show until the drive is back.
  Settings > Layout > Home has the switch.
- **Library** (the row in the sidebar, or `:library`) shows the films, series and music of the folders that you choose.
  It offers your Videos and Music folders first. `:library films`, `series` or `music` opens a page. `:library folders` adds or
  removes folders, and `:library scan` or F5 reads them again.
  Series are grouped by season from the file names (`S01E02`, `1x02`, a "Season 1" folder). **Continue** plays the next episode.
  Songs are grouped by artist and album from their tags, or from the names of their folders when a file has no tags.
  Short videos without a year are in "Other videos". Ctrl+F searches, the sort is by name or newest first, and Esc goes back.
  Conqueror only reads the files. It uses no online film database. New and changed files appear while the view is open.
  Settings > Layout has the switch for the row.
- **Last watched** in Sort orders videos by recent playback.
- **Private playback** in Ctrl+K turns the history off for new playback sessions.
- **Mark watched** and *Clear progress* are in the context menu of selected videos and in the palette.
- A player that closes late cannot replace the position from a newer session. Clear wins over a player that is
  still open. A watched video starts again from the beginning.

The source is `src/watch.c`, with the database migration 6. For a player, `watch_begin` starts a session,
`watch_checkpoint` saves the position and length, and `WATCH_ENDED` marks the video as watched. Conqueror ignores
a checkpoint from a session that is older than the newest one. Private playback saves nothing.

### Play

- Point at the tile of a video, or give it the focus, for *Play*, or *Resume* and *Start over* when it has
  progress. The context menu and the palette have the same actions.
- A double-click or Enter on a video resumes it in the preferred player: Conqueror Player, or VLC if you set it in
  Settings. The default app of Windows for the type does not change this.
- A double-click or Enter on an audio file (for example mp3, flac or wav) plays it from the start in the same
  player, with its visualiser. Conqueror keeps no watch history of audio. The player counts plays for its smart shuffle.
- Conqueror cannot follow a player that you start outside it (for example from File Explorer), so that player
  saves no progress.

### mpv

Conqueror starts mpv with `--input-ipc-server` on a pipe with a random name. It talks to the pipe only if the pipe
belongs to the mpv that it started. It saves the position every 5 s during playback, on pause, after a seek, when
the file ends, when a playlist moves on, and when mpv quits or stops with an error.

Conqueror looks for mpv in this order:

1. The `player.mpv` setting.
2. `CONQUEROR_MPV`.
3. Conqueror Player, when it is installed.
4. `mpv.exe` next to `Conqueror.exe`, or in an `mpv` folder there.
5. `PATH`.
6. The Links folder of winget.
7. The App Paths entry of Windows, where the mpv installer registers it.

When Conqueror closes, it saves the position of each player and leaves mpv open. It does not follow that mpv after
this. *Locate mpv* in Ctrl+K selects `mpv.exe` or `ConquerorPlayer.exe` and saves it in the `player.mpv`
setting. [mpv.md](mpv.md) has the technical detail.

### Conqueror Player

`ConquerorPlayer.exe` is mpv as a library (`libmpv-2.dll`, loaded at run time) in a window of Conqueror, with
controls that Bare draws. It takes the command line of mpv and serves the IPC of mpv, so Conqueror follows it as
it follows `mpv.exe`, and saves it as `mpv`. It reads `mpv.conf`, `input.conf` and the scripts of mpv. It does not
load scripts that replace the on-screen controls of mpv, such as uosc or ModernX. It also leaves out `autoload`,
because the player puts the files of the folder into the queue itself.

The window has three layers:

1. The window of Bare, at the bottom, takes all input.
2. The video window of mpv is above it.
3. A layered window on top shows each frame that Bare draws (`bare_window_frames`) with alpha for each pixel. The
   edges, corners and shadows of the controls blend with the video. Windows cannot make a GPU swapchain window
   transparent, so the picture of Bare itself stays hidden.

Bare's window owns the two upper windows, and the mouse passes through them.

Controls:

- A seek bar with the buffered part, chapters, an A-B loop, and a frame from the position of the mouse. A second,
  hidden mpv takes the frame.
- Play, previous and next in the playlist of the folder (`autocreate-playlist` of mpv), the time (click for the
  time left), speed, playlist, audio and subtitle tracks, subtitle load, volume and fullscreen.
- **Up next.** At the end of a video, a card counts down 8 s, then the next video in the folder plays unless you
  cancel. The `keep-open=always` option of mpv keeps each file on its last frame.
- **Picture in picture** (Alt+P or the button at the top) puts a small window in a corner, above all windows.
- **Right-click** shows all actions, also screenshots and statistics.
- **All mpv options, commands and keys** (Ctrl+comma) shows every option of mpv with its choices and default.
  Changes apply immediately and stay in `%APPDATA%\Conqueror\player.conf`. You can also run each mpv command and
  see each key binding.

Keyboard:

- Tab and Shift+Tab move through the controls. The controls stay visible while one has the focus. Enter or Space
  presses it. The arrow keys move a Volume control with the focus. Esc gives the keys back to mpv.
- A menu that you open from the keyboard takes the focus. The focus goes back to its button when it closes.
- In a window that is narrower than 560 pixels, Volume and Mute are in the Audio track menu.

All other keys go to mpv as key presses with the key names of mpv for Windows:

- Special keys and the keypad use their mpv names, with Num Lock on and off. The extended-key bit separates them
  from the navigation keys.
- All other keys use the text that the current layout makes with Shift and Caps Lock applied.
- The modifier state is that of mpv. Left Ctrl with Right Alt is AltGr, which makes a character.
- The default bindings of mpv and the bindings in your `input.conf` work. For example, Ctrl++ and Ctrl+KP_ADD
  change the audio delay, Alt+arrows pan, Ctrl+arrows jump between subtitles, KP1 to KP9 and Ctrl or Alt with a
  keypad number scale, pan and rotate, `[` and `]` change the speed, and the Back and Forward mouse buttons are
  MBTN_BACK and MBTN_FORWARD.
- The position of the pointer goes to mpv (its `mouse` command) on every move and before every key. So Ctrl+wheel
  zooms around the pointer, and Ctrl+drag on the picture pans.
- Each wheel message is one key press, scaled by the number of notches, with the modifiers of that moment.
- A set of weak bindings (`conqueror`) is above the built-in bindings of mpv and below `input.conf`. Alt++, Alt+-,
  Alt+KP_ADD, Alt+KP_SUBTRACT, ZOOMIN and ZOOMOUT zoom toward the pointer (toward the middle when the pointer is
  outside). The plus key works without Shift: Alt+= zooms in and Ctrl+= adds audio delay.
- A double-click or Alt+Enter turns on fullscreen. A single click pauses. The controls hide after 2 s without
  movement during playback.

The side panel (Ctrl+L) has the queue. For music it also has lyrics, an equalizer, crossfade, even loudness and a sleep timer. For videos it
has the picture, the subtitles and the sound. *Get song details* finds tags, shows each change before it writes, and has Undo. *Get lyrics*
finds the words of many songs, and *Save as .lrc* puts them next to the songs. Each song has a
cover. [player.md](player.md) has the rules.

The source is in `src/play/`. [build.md](build.md#conqueror-player) tells how the build finds libmpv.

### Visualiser

A file without video shows an ASCII spectrum, 3D Particles (a ring and particles), a Phonk preset or a custom visualiser. They move with the sound, in
step with mpv. The visualiser reads the samples through the bundled ffmpeg. For a network stream, an archive
entry and an EDL, it shows an idle animation. The *Visualiser* tab of Ctrl+comma sets the style and options.
[player-visualiser.md](player-visualiser.md) has the technical detail.

All visualisers are in one library with lists: ASCII, 3D, Phonk, NCS (a ring of 100,000 dots), Shapes and the lists of the user. Anybody can make one. One is a `.cqvis` file: a small Lua program that gets the sound and draws shapes, without
access to files or the internet. Six are built-in. The player copies one for the user to change, and shows each change when the file is saved.
Own settings of a file show in the tab, and an export has the visualiser too. The guide is [docs/visualizer-sdk](../visualizer-sdk/README.md).

### Frames on video tiles

Keep the mouse on the picture of a video and move across it. A frame from that point of the video shows, with the
time. This needs Conqueror Player, and it does not work for online-only files. Conqueror releases the file 1.5 s
after the mouse leaves, so you can rename or delete it.

### No player

Play opens the video in the default player of Windows, and a sheet offers *Install mpv* or *Install VLC*, and
*Don't show this again* (the `player.offer` setting). The install uses winget (`shinchiro.mpv` or
`VideoLAN.VLC`) in a console window of its own. When winget finishes, Conqueror selects the player and the next
Play uses it. Without winget, the button opens the download page of the player.

### VLC

`ConquerorVLC.exe`, next to `Conqueror.exe`, is a small player window around LibVLC 3.0.

- It has a control strip (play and pause, time, a bar to click or drag), fullscreen, and audio and subtitle track
  menus on right-click.
- Keys: Space or K, Left and Right for 5 s (with Ctrl 30 s), J and L for 10 s, Home, Up, Down and the wheel for
  volume, M, A for the next audio track, S or V for subtitles, F, Enter or a double-click for fullscreen, Esc, Q.
- It loads LibVLC at run time from a `vlc` folder next to `Conqueror.exe`, then from `CONQUEROR_VLC_DIR`, then from
  an installed VLC. It refuses versions other than 3.x.
- It makes its own pipe (first instance only) and sends the same events as mpv, so watch history treats both the
  same. The history records the player as `mpv` or `vlc`.
- **Play videos in mpv** and *Play videos in VLC* in the palette set the `player` setting. If the selected player
  is not installed, the other one plays. With both installed, the context menu also has *Play in VLC* or *Play
  in mpv*.

[libvlc.md](libvlc.md) has the technical detail.

### Posters and lengths

- A JPEG photo shows upright in Thumbnails, the file cards, the preview pane, Quick look and the snapshots of the Git
  timeline, for all eight EXIF orientations. Bare turns the pixels (`src/orient.h` in Bare).
- A video tile shows the picture that the thumbnail providers of Windows make (as File Explorer does, from the
  thumbnail cache of Windows). Bare decodes a frame only when there is none.
- Bare loads the newest pictures first on its workers. It does not read a picture that leaves the view before its
  turn.
- Conqueror never opens an online-only file, so nothing downloads. It shows a thumbnail only if Windows has one.
- Lengths come from the properties of each visible video (System.Media.Duration, the Length of File Explorer). One
  background thread reads them, with at most 64 in the queue, newest first. A row that leaves the view leaves the
  queue.
- Conqueror keeps up to 20,000 lengths on disk, matched by size and modification time. They show at the bottom
  right of a tile. A property handler that takes more than 10 s is abandoned, and the file shows no length.
- Every video tile has a progress bar below the picture. It is empty until you play the video. It uses the stored
  length until a player reports its own.
- If the providers and Bare find no picture, `ffmpeg.exe` makes a poster in a separate process, if it is
  available. Conqueror finds it through `CONQUEROR_FFMPEG`, next to Conqueror, or on `PATH`. One decode runs at a
  time, requests for tiles that left the view drop, and the cache of posters has a limit. *Clear thumbnails*
  also clears these posters. Online-only videos use the thumbnail cache of Windows.

The source is `src/media.c`, with the database migration 7 (`media_cache`). [thumbnails.md](thumbnails.md) has the
technical detail.

## Code editor

Text files open in an editor in the preview pane and in the Editor tab. [code-editor.md](code-editor.md) gives the
limits, the encodings, the read-only rules, the save sequence, the failure results and the limits of regular
expressions.

- **Preview pane.** Every text file shows the editor, with wrap on. The editor decides from the first 16 KB of the
  content, not from the name. A file with no extension, a dot file and an unknown extension open as text when the
  bytes are text. A binary file keeps the classic preview. For a known text name, the empty editor frame shows
  immediately and the content loads after 120 ms. You can edit and save there.
- When you select another file, a document with changes stays open in the Editor tab, and a toast says so.
- A large file (more than 16 MB, or a line longer than 32 KB) shows the read-only large-file view. An archive entry
  shows the editor when its copy is ready. An entry larger than 16 MB keeps the classic preview. An online-only
  file shows a notice.
- **Editor tab.** *Open in editor* (in the pane and in the item menu) or `:coder <file>` opens it after the
  folder tabs. It has document tabs, a tool row, the editor (line numbers, minimap, word wrap, automatic
  indentation, brackets, undo) and a status line (line and column, language, encoding, line endings, indentation,
  the read-only reason). Ctrl+S saves. Ctrl+W closes a document and asks first if it has changes. When you close
  the window, the editor asks about all documents with changes.
- **Changed lines.** A bar at the line numbers shows what is different from the last commit: green for added lines, blue
  for changed lines and a red mark where lines were removed. The minimap has the same colours, and a strip at its right side
  shows all the changes of the file. The preview pane shows them too. A file outside a repository compares with the text
  from when you opened it. Alt+F5 and Alt+Shift+F5 go to the next and the previous change. `:coder changes` turns the
  marks off.
- **Syntax colours** come from tree-sitter for C, C++, JSON, Markdown, Python, JavaScript, Rust, Bash, YAML and
  Lua, in a document of 2 MB or less.
- **Find and replace** (Ctrl+F, Ctrl+H) take plain text or a regular expression (PCRE2), with match case and whole
  word. Ctrl+G goes to a line. Ctrl+Shift+O opens "Go to symbol".
- **Find in folder** (Ctrl+Shift+F, or `:coder folder [folder]`) searches the text files of a folder and its
  subfolders. The results are grouped by file, and Enter opens the file at the match. *Replace all* opens a
  review sheet with a check box for each file and the text before and after. Only its Run button changes the
  files. It skips a file that changed after the search and a file that is open with changes. There is no undo.
- **Hex view** (`:coder hex`) shows the bytes of a file of any size, 4 MB at a time, with an offset field.
- **Safe saves.** A save writes a temporary file in the same folder and puts it in place with `ReplaceFileW`. So
  the file keeps its ACL, its streams (the mark of the web) and its links. If a save fails, the original file and
  the text in the editor stay. The editor never overwrites or makes again a file that changed on disk or is gone
  without a question.
- **Encodings and line endings.** The editor keeps UTF-8 (with or without BOM), UTF-16 LE and BE, the ANSI code
  page, and the line endings LF, CRLF, CR and mixed. It makes a document editable only when the bytes come back the
  same. The status line has a button for the encoding and one for the line endings. `:coder encoding`,
  `:coder reopen` and `:coder eol` do the same.
- **Changes on disk.** The editor watches the open files. A document without changes loads again. A document with
  changes shows a bar with Compare, Reload and Keep my changes. A deleted or moved file has its own bar.
  `:coder compare` and `:coder reload` do the same.
- **Large files** open read-only in a view that reads only the lines on the screen. It has Go to line and Find.

Tree-sitter (MIT), its grammars (MIT) and PCRE2 (BSD) are part of the program.

## Automation

Rules run commands when something happens: a file appears in a folder, a time comes, you press a hotkey, or you
choose a row in the item menu. A rule is a few lines of YAML in `%LOCALAPPDATA%\Conqueror\rules`.
[rules.md](rules.md) gives the format and the limits. [automation-examples.md](automation-examples.md) has 20
examples.

- **`:rules show`** opens the Rules sheet. It shows each rule with its state (On, Paused, Off, Needs review, Has
  errors), Pause, Resume, Review, Run now and the Run log tab. `:rules new` makes a rule file from an example.
- **Safety.** A rules file that you did not make, or that came from the internet, needs your review before it runs.
  A rule that changes files shows a dry run first. A rule can move, copy and put items in the Recycle Bin. It
  cannot delete permanently or run a program. Conqueror pauses a rule that runs too often.
- **Hotkeys and the item menu.** A `hotkey` trigger sets a global hotkey for a rule that is on. A `context`
  trigger adds a row to the item menu when the conditions match all selected items.
- **Lua scripts.** A rule can run `script: sort.lua`, a Lua 5.4 file in the rules folder. A script needs review,
  runs in a sandbox with time and memory limits, and changes files only through rule commands.

Lua (MIT) runs the scripts. Libyaml (MIT) reads the rules files.

## Video editor and downloads

The video editor (`:edit`) runs `ffmpeg.exe` and `ffprobe.exe`. An export that encodes again makes H.264, HEVC or
AV1. It uses the encoders of the graphics card (NVIDIA NVENC, Intel Quick Sync, AMD AMF, Direct3D 12, Media
Foundation) that pass a short test encode. When they fail, it uses a processor encoder. See
[video-editor.md](video-editor.md), section "Hardware export".

- An edit is saved as a project file (`.cqedit`). Conqueror also keeps a copy while you edit, and offers it after a crash.
- You can drag clips to a new place, select more than one clip, and set speed, crop, turn, flip, color, sound and fades
  for each clip. Two clips can change with a cross-fade or through black.
- Titles, pictures and music have their own rows in the timeline. The music can become quieter while someone speaks.
- *Export* makes a video, a sound file (MP3, M4A or WAV), a GIF or a picture. Without filters, it copies the video with
  no quality loss.

The download manager (`:download`, the Downloads tab) runs `aria2c.exe` for files, torrents and magnet links, and
`yt-dlp.exe` for video pages. The build does not include them. `ConquerorRemote.exe` finds them through
`CONQUEROR_ARIA2` and `CONQUEROR_YTDLP`, next to itself (also in a `tools` folder), in the Links folder of winget,
or on PATH. The Downloads tab offers to install a missing program with winget (`aria2.aria2`, `yt-dlp.yt-dlp`).
The list of downloads is in `%LOCALAPPDATA%\Conqueror\downloads`. `CONQUEROR_DL_DIR` changes this.

- **Options of a download.** Videos: quality, file format, sound format, subtitles, playlist items, a part of the video, cookies. Files: name,
  checksum, user name, header. Torrents: the files, the seed ratio, more trackers. `[01-20]` in a link makes 20 links.
- **After an error of the network**, a download tries again after 10 seconds, 30 seconds, 2 minutes, 10 minutes and 30 minutes.
- **Download settings** (`:download limits`): speed limits, slow hours, retry, seed ratio, proxy, folders by type, and an offer for links that you copy.
- **Settings > Files > Downloads**: continue after Conqueror closes, and open magnet links and torrent files of other programs. Both are off at first.
- **Files of yours.** A download never writes into a file that is there. It gets a different name.
- **YouTube.** yt-dlp needs Deno or Node.js for all formats (`winget install DenoLand.Deno`). On Windows, only the cookies of Firefox and a
  `cookies.txt` file work, because Chrome, Edge and Brave lock their cookies.

## Compare and duplicates

These tools show in place of the folder view of a tab.

- `:compare FOLDER` compares the folder of the tab with another folder. With no folder, it compares this pane
  with the other pane. It shows what a sync copies and deletes, and you can change the action of each item. A sync moves
  the items that it replaces or deletes to the Recycle Bin first. One Ctrl+Z undoes all of it.
- `:duplicates` finds the files with the same bytes.
- `:diskmap` opens [Tree view](#tree-view).

## Updates and About

*Settings > About* (or `:about`) shows the version, the licenses and the links of the project.

A copy that setup installed checks GitHub once a day. It downloads a new version, checks it, and installs it when you
close Conqueror. *Restart and update* installs it at once. *Update automatically* turns this off. `:update` checks now.
A portable copy and the Linux version only show that there is a new version.

## Default file manager

Setup has the option *Open folders in Conqueror*, selected on a new install. Folders that you open from the
desktop and from other apps then open in Conqueror. *Settings > Startup* (or `:fm on` and `:fm off`) changes it
later. An update keeps your choice. If the setting is off and you did not choose, Conqueror asks at start, at most
two times.

The helper `ConquerorOpen.exe` gets each open. It starts Conqueror for a folder, a drive, a share, This PC or
Home. It gives the Control Panel, the Recycle Bin and other shell folders to File Explorer. `:explorer` opens the
current folder in File Explorer.

- **Undo.** The setting off (or `:fm off`, or Undo in the toast) restores the exact values from before.
- **All users.** `:fm on all` applies it to every user of this PC and asks for an administrator.
- **Win+E.** Newer Windows 11 builds ignore the Win+E setting. *Catch File Explorer windows* (on with the
  setting) closes a new File Explorer window of a folder and opens the folder in Conqueror. In a test, the window
  was hidden 47 ms and closed 78 ms after it opened.
- **Show in folder.** "Show in folder" in a browser, "Open file location" and the same command of other apps open
  the folder in Conqueror with the file selected.
- **Options.** The notification area icon, and *Folder jump*: Ctrl+G in an Open or Save dialog of another app
  goes to the folder that you opened last in Conqueror. The helper runs in the background while one of these
  options is on.
- If Windows removes the setting, Conqueror tells you at start. The uninstaller gives the folders back to File
  Explorer.

[default-fm.md](default-fm.md) has the research on this.

## File picker and file dialogs

The switch **Use Conqueror to open and save files** is at the top of *Settings > Startup*. `:dialogs on` and `:dialogs off` do the
same. It sets both parts:

- **Other apps.** It replaces their Open and Save dialogs. Setup turns it on, if you do not clear the option. Apps that run as
  administrator keep the Windows dialog. See [the list](file-dialogs.md). *More options* has a list of apps that keep the Windows dialogs.
- **Use the Conqueror picker inside Conqueror** is for the requests of Conqueror itself: a folder, files for an archive,
  cover art, folder pictures and the place of a program. A saved setting has priority over the choice in setup. If the picker
  cannot start, Conqueror opens the Windows dialog.

The setup option *Conqueror for Open and Save dialogs* turns on both. It is chosen on a new install. If you turn the setting
for other apps off, in Settings or in setup, the next setup keeps it off. A silent setup never turns it on by itself.

An app can start the picker directly. Pass each argument separately and redirect standard output.

```text
Conqueror.exe --picker open --dir "C:\Projects" --filter "*.txt;*.md"
Conqueror.exe --picker multi --title "Choose attachments"
Conqueror.exe --picker folder --dir "C:\Projects"
Conqueror.exe --picker save --dir "C:\Projects" --name "Draft" --ext txt
```

- The picker writes absolute paths in UTF-8, one for each line. Read the stream while the process runs. Use the result only
  after exit code 0. Code 1 is Cancel. Code 2 is a bad request or a write failure.
- Save checks the name, asks before a replacement and gives the path. The app that started the picker writes the file.
- A filter is one group with semicolons. The type button changes between that group and all files.
- Open has a board at the lower left. Ctrl+V, a click or a drop puts copied files on it, and Open gives them to the app. A copied path
  works too. A copied folder opens in the list. Open with several files adds to the board; a file selected in the list empties it.
- Alt+N goes to the name, Ctrl+L to the location and Ctrl+F to the search. Alt+P shows or hides the preview.

`tools\test_picker.ps1` and `tools\test_dialogs.ps1` do the checks of the keys and the results.

## Workspaces, plugins and portable mode

- **Workspaces.** `:workspace save <name>` keeps the tabs (folder, sort, view, column widths), the panes with
  their places and sizes, and the sidebar and preview pane with their widths. `:workspace open <name>` saves the open
  workspace first and then opens the other one. Ctrl+Shift+T opens the tabs that were open before.
  `:workspace show` (or *Settings > Startup*) opens the Workspaces sheet.
- **Plugins.** A plugin is a folder in `<state folder>\plugins` with `plugin.json` and Lua scripts. It can add
  commands (`:<plugin> <word>`), columns in the details view, previews in Quick look and sidebar sections. A plugin
  runs only after you review it: *Trust this version*, or *Trust the publisher* for a good signature
  (`tools/sign_plugin.ps1`). A change to a file needs a new review. A plugin command has the dry run and the checks
  of a rule. Columns, previews and sidebar sections cannot run commands. `:plugin new` makes a sample.
- **Portable mode.** `:portable on` (or *Settings > Startup*) puts the file `Conqueror.portable` next to
  `Conqueror.exe` and copies the state to `ConquerorData`. At the next start, Conqueror and its helpers keep all
  state there and write nothing to the registry or to `%LOCALAPPDATA%`. The default file manager setting is not
  available in portable mode. The file `Conqueror-<version>-portable.zip` of a release has portable mode on from the start.

## Saved state

Conqueror keeps settings, pinned folders, tabs, folder views and history for each Windows user in
`%LOCALAPPDATA%\Conqueror\state.db` ([SQLite](https://sqlite.org/)). `CONQUEROR_STATE_DIR=<folder>` uses another
folder for one run. Tests and fixtures use this.

- **Writes.** One background thread writes in batches, so the window never waits for the disk. A clean exit writes
  all that is in the queue.
- **Upgrades.** Numbered migrations in `src/db.c` apply in one transaction. Conqueror does not change a file from a
  newer version.
- **Problems.** Conqueror keeps a damaged file as `state.db.damaged-<time>` and starts a new one. It reads a
  read-only file, or a file from a newer version, but does not write it in that run. It tells you one time.
- **Network folders.** A redirected `%LOCALAPPDATA%` uses a rollback journal and not WAL.

[schema.md](schema.md) and [sqlite.md](sqlite.md) have the technical detail.

### Settings

Saved settings include the appearance, the theme (Windows, dark or light), the motion (Windows, full or reduced),
the glass (frosted, clear or opaque), hidden items, the preview pane, the sidebar and the widths of the details
columns. High contrast follows Windows. A run with `CONQUEROR_APPEARANCE` set saves none of them, so a capture
never changes your choices.

### Sidebar

- The sidebar has groups: Recent, Pinned, Smart folders, Devices, Tools, Network, Recycle Bin and the sections of plugins.
  Click the header of a group to collapse it or to expand it.
- **Tools** has a row for each tool: Clean, Downloads, Games, Library, Code editor, Video editor, Terminal, Storage graph,
  Disk map, Duplicate files, Rules and Seeds.
- Point at a header and click the X to hide the group. The message has Undo. Right-click a group or a tool for *Hide from
  sidebar*, *Move up*, *Move down* and *Collapse all*. A hidden tool still operates from the menus and the palette.
- *Settings > Sidebar* brings each group and tool back, and sets the width: Narrow, Medium, Wide or Extra wide. You can also
  drag the edge of the sidebar.
- Each profile has its own tools and its own width. What you set stays.
- `:sidebar`, `:sidebar show|hide <part>`, `:sidebar size <width>`, `:sidebar collapse|expand|reset` do the same.

### Pinned folders

- Right-click a folder (in the list, the sidebar or Home), or the empty space of a folder, and choose *Pin to
  sidebar* or *Unpin from sidebar*. You can also drag a folder to the Pinned section.
- The menu of a pin in the sidebar also has *Move up* and *Move down*. You can have up to 32 pins.
- Until you change the list, it holds the known folders (for example Desktop and Downloads).
- Conqueror keeps a pinned known folder as that folder (`known:music`) and not as a path. It opens where Windows
  has the folder, also after a move (Properties > Location). A pin that was saved with the old place also follows.
- A pinned folder with the name of a known folder (for example `F:\Music`) shows the icon of that known folder.
- **Replace…** in the menu of a pinned folder puts a different folder in its place.

### Session

- Open tabs come back at the next start, each with its Back and Forward history, the item with the focus and the
  scroll position. The same tab is active.
- A folder on the command line opens as one more tab.
- Turn this off with *Restore previous session* in the More menu of the dock, or in Ctrl+K.
- A tab whose folder is gone shows "This folder doesn't exist". The other tabs open as usual.
- Ctrl+Shift+T opens the last 16 closed tabs with their history, also after a restart.
- Conqueror writes tabs when they change, at most every 2 seconds, and at exit. A run with `CONQUEROR_APPEARANCE`
  does not restore or save them.

### Folder views

- The last section of the View menu saves the order, layout and column widths for *This folder*, *This folder
  and subfolders* or *All folders* (also in Ctrl+K).
- A folder uses the nearest saved view: its own, then the closest folder above it that was saved with its
  subfolders, then the view for all folders. The tick and the heading of the section show which one applies.
- **Use inherited view** removes the view of the folder.
- Folders match however you open them (Home, a typed path in any case, or a restored tab).
- With nothing saved, a folder keeps the current view of the tab. Column widths belong to each tab.

### History

- Conqueror keeps the last 100 folders that you opened, searches that you ran (Enter, or leaving the box with text
  in it) and commands that you ran from the address bar.
- The address bar suggests recent folders whose path contains the text, with the mark *Recent*. For a command, it
  also suggests earlier commands that start with it, with the mark *Run before*. A selection only fills the field.
- Recent searches show below the empty search box.
- The Recent files of Windows on Home do not belong to Conqueror, and Conqueror does not change them.
- **Clear history** (More menu of the dock, or Ctrl+K) asks first, then clears recent locations, searches, closed
  tabs and command history, each on its own. Pinned folders, saved views and open tabs stay.
- **Remember commands I run** turns command history off and does not clear it.
- **Clear playback history** removes saved video positions and watched status.
- **Clear thumbnails** removes the saved video lengths and the posters that Conqueror made. The posters in the
  thumbnail cache of Windows, which File Explorer also uses, stay.
- **Clear document text** removes the text that searches inside documents keep. The documents stay.
