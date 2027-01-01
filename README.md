<p align="center">
  <img src="res/icon/graphite.svg" width="112" alt="Conqueror logo">
</p>

<h1 align="center">Conqueror</h1>

<p align="center">
  <b>Paste a huge folder and open any file in it right away, while the copy is still running.</b><br>
  A free file manager for Windows 10 and 11, written in C.
</p>

<p align="center">
  <a href="https://github.com/CoolNinja2009/Conqueror/releases/latest"><img alt="Latest release" src="https://img.shields.io/github/v/release/CoolNinja2009/Conqueror?label=release&color=7be03a"></a>
  <a href="https://github.com/CoolNinja2009/Conqueror/releases"><img alt="Downloads" src="https://img.shields.io/github/downloads/CoolNinja2009/Conqueror/total?label=downloads&color=7be03a"></a>
  <a href="https://github.com/CoolNinja2009/Conqueror/actions/workflows/build.yml"><img alt="Build" src="https://github.com/CoolNinja2009/Conqueror/actions/workflows/build.yml/badge.svg?branch=master"></a>
  <a href="https://github.com/CoolNinja2009/Conqueror/actions/workflows/lint.yml"><img alt="Lint" src="https://github.com/CoolNinja2009/Conqueror/actions/workflows/lint.yml/badge.svg?branch=master"></a>
  <br>
  <a href="#download"><img alt="Windows 10 and 11" src="https://img.shields.io/badge/Windows-10%20%7C%2011-0078d4"></a>
  <a href="docs/notes/linux.md"><img alt="Linux: build from source" src="https://img.shields.io/badge/Linux-from%20source-e0a92a"></a>
  <a href="docs/notes/macos.md"><img alt="macOS preview" src="https://img.shields.io/badge/macOS-preview-8a8f98"></a>
  <a href="#build"><img alt="C11" src="https://img.shields.io/badge/C-11-5c6bc0"></a>
  <a href="https://github.com/CoolNinja2009/Bare"><img alt="Built with Bare" src="https://img.shields.io/badge/UI-Bare-5c6bc0"></a>
  <a href="LICENSE"><img alt="Licence: AGPL-3.0" src="https://img.shields.io/github/license/CoolNinja2009/Conqueror?color=5c6bc0"></a>
  <a href="https://github.com/CoolNinja2009/Conqueror/commits/master"><img alt="Last commit" src="https://img.shields.io/github/last-commit/CoolNinja2009/Conqueror?color=5c6bc0"></a>
  <a href="https://github.com/CoolNinja2009/Conqueror/stargazers"><img alt="Stars" src="https://img.shields.io/github/stars/CoolNinja2009/Conqueror?style=flat&color=5c6bc0"></a>
</p>

<p align="center">
  <a href="#download"><b>Download</b></a> ·
  <a href="#a-look-around">Screenshots</a> ·
  <a href="#benchmarks">Benchmarks</a> ·
  <a href="#all-features">Features</a> ·
  <a href="#build">Build</a> ·
  <a href="docs/theme-sdk/README.md">Make a theme</a>
</p>

![24 videos are copied from a USB stick. All of them are in the new folder at once, and one plays while the copy is still running](docs/images/instant-files.webp)

This is a real copy of 24 videos (8 GB) from a USB stick to an SSD. The files are in the new folder about a second after the click, and
number 17 plays when less than 1% is copied. The one cut is between the file list and the player.

- Any program can open the files. A program waits only for the parts that it reads. To copy one of them again before it is complete, use
  Conqueror: File Explorer can show an error.
- The copy goes on after you close Conqueror. At the end you have ordinary files.
- It starts by itself for copies of 32 MB or 500 files from a USB or network drive, and of 2 GB or 20,000 files from a fixed drive.
- The target must be an NTFS drive, and no name in the copy can be there already. Any other copy is an ordinary one.
- It doesn't make a slow drive faster, but you don't have to wait for it.

It also has tabs, split panes, fast search, archives that open as folders, Git history, a disk map, a media player and a code editor.
Conqueror is written in C11 on its own UI framework, [Bare](https://github.com/CoolNinja2009/Bare). There is no web view in it.

## Download

1. Get `Conqueror-<version>-setup.exe` from the [latest release](https://github.com/CoolNinja2009/Conqueror/releases/latest).
2. Run it. It needs 64-bit Windows 10 or 11, and it installs for you only, without an administrator.

To use it without an installation, get `Conqueror-<version>-portable.zip` from the same page. Extract it and start `Conqueror.exe`.

The setup program has no signature, so Windows can show a warning. To check the file, compare its SHA-256 with `SHA256SUMS` on
the same page:

```powershell
Get-FileHash .\Conqueror-1.0.4-setup.exe
```

On a new install, the option *Open folders in Conqueror* is selected. Clear it if you want to keep File Explorer for that.
An installed copy gets new versions from GitHub and installs them when you close it. *Settings > About* turns this off.

There is no Linux package yet, but you can [build one](docs/notes/linux.md). The [macOS version](docs/notes/macos.md) is an
early preview with fewer features.

## A look around

![A folder of photos in Conqueror, with large thumbnails and the storage graph above them](docs/images/home-photos.webp)

### Files that take no space

Do you have the same file in an archive, in a second copy or as a download? **Shrink to seed** gives its space back. The file keeps its
name and size, and its content comes back when you open it. Conqueror compares the whole file with its source first. Keep that source:
without it, the content can't come back. [How seeds work](docs/notes/seeds.md)

### Git history above your files

Each mark is a commit. Click one to see its author, its files and the diff. **Ctrl+Shift+G**

![The Git timeline with a commit, its changed file and the diff](docs/images/git-timeline.webp)

### Where the space went, and when

The storage graph shows how a folder or a drive grew, what came in each week, and where it goes next. **Ctrl+Shift+U**

![The storage graph of a folder over one year, with a log of each week](docs/images/storage-graph.webp)

The Tree view shows what is large now. Type `:view tree` in the address bar.

![The Tree view: folders and files as rectangles, coloured by type](docs/images/tree.webp)

### A code editor

It has syntax colours, a minimap and find and replace in folders. Lines that are different from the last commit have a mark.

![The code editor with a C file and marks on the changed lines](docs/images/code-editor.webp)

### Each action from the keyboard

**Ctrl+K** finds any command. The address bar also takes programs (`git status`) and commands (`:group type`).

![The command palette with the results for "group"](docs/images/command-palette.webp)

### Pick a look

The clip at the top shows **Liquid**, the default, where the liquid in the sidebar shows how full the drive is. These are three of the others:

| Normal | Nexus | Ink |
|---|---|---|
| ![Normal, a light look with the layout of File Explorer](docs/images/look-normal.webp) | ![Nexus, a dark look with file cards](docs/images/look-nexus.webp) | ![Ink, a plain dark look](docs/images/look-ink.webp) |
| The layout of File Explorer | File cards, a storage gauge and an Inspect pane | One plain sheet that uses very little memory |

Compact, Ember and Paper are in *Settings > Appearance* too. You can change the colours, or write your own look with the
[Theme SDK](docs/theme-sdk/README.md). All looks respect reduced motion and high contrast.

## Benchmarks

Conqueror 1.0.0 next to [RustyFiles](https://github.com/gelenmedya/rustyfiles) 1.3.4, another fast file manager for Windows. Lower
is better, and the better number is bold. Where the two are within 5%, no number is bold.

| Work | Conqueror | RustyFiles |
|---|---:|---:|
| Find a name in `C:\Windows` | **1,015 ms** | 1,279 ms |
| Delete 10,000 small files permanently | **401 ms** | 480 ms |
| Unpack a ZIP with 10,000 small files | 1,762 ms | 1,826 ms |
| Copy 10,000 small files | 1,448 ms | 1,466 ms |
| Copy one file of 1 GB | 469 ms | 457 ms |
| Cold start until the files show, 1,000 files | **72 ms** | 242 ms |
| Cold start until the files show, 100,000 files | **153 ms** | 244 ms |
| Cold start until the whole window is complete, 1,000 files | **169 ms** | 242 ms |
| Start with a process that waits in the background, 1,000 files | 74 ms | **64 ms** |
| Memory with 1,000 files open, after a cold start | 60 MB | **43 MB** |

Conqueror 1.0.3 next to [Arke](https://github.com/Koimsurai/Arke) 0.15.1, with the same rules:

| Work | Conqueror | Arke |
|---|---:|---:|
| Move 3,000 files to the Recycle Bin | **2,558 ms** | 2,765 ms |
| Move 3,000 files on one drive | **1,357 ms** | 1,521 ms |
| Copy 20,000 files | 3,169 ms | 3,263 ms |
| Delete 20,000 files permanently | 820 ms | **775 ms** |
| List a folder with 100,000 files, sorted | **56 ms** | 71 ms |
| Copy 300 files to a USB stick | **3,858 ms** | 4,889 ms |
| Cold start until the files show, 3,000 files | **81 ms** | 274 ms |
| Cold start until the files show, 100,000 files | **81 ms** | 618 ms |
| Start with a process that waits in the background, empty folder | 90 ms | **40 ms** |
| Memory with 3,000 files open, after a cold start | 63 MB | **47 MB** |
| Make the index of the names on all drives | 94 s | **59 s** |

The index of all drives is new in 1.0.3 and off until you turn it on (Settings > Search). With it, a search of `C:\` with 2.4 million
names takes 9 to 33 ms in place of 2.4 to 2.9 s. We did not measure the time of a search in Arke.

We made Conqueror and ran these tests ourselves, on one PC (Ryzen 7 7700X, NVMe SSD, Windows 11, Defender on). The numbers are medians.
The start times and the memory are for the look Normal. The default look, Liquid, can't be timed in the same way, and it needs more memory.
[benchmarks.md](docs/notes/benchmarks.md) has the method, all results and the limits.

## All features

Open a group to see what is in it. [features.md](docs/notes/features.md) has the keys and the limits of each one.

<details>
<summary><b>Navigation and views</b></summary>

- Tabs that you drag between windows, split view, Back, Forward, Up, and the session from the last run.
- Pinned folders, a folder tree, recent folders, This PC and saved folder views.
- Sidebar: groups that you can collapse, move and hide, with a row for each tool. *Settings > Sidebar* brings them back.
- Details, List, Content and thumbnail layouts, Group by, a column chooser and a Details pane.
- A preview pane (Alt+P). Document previews need Windows x64.
- Quick look (Space) for pictures, PDF and Office files, fonts, audio, archives and text. It includes a metadata
  editor and a batch picture converter.

</details>

<details>
<summary><b>Commands and search</b></summary>

- The address bar takes paths, `%VARS%`, programs and `:` commands. Only Enter runs a command.
- A command palette (Ctrl+K) with all actions and their shortcuts.
- Search by name with filters, wildcards, regular expressions and ranks, in this folder, in selected folders or
  on all drives (This PC).
- An index of the names on all NTFS drives makes a search of whole drives almost immediate. It is off until you turn it on.
- Search inside files needs `rg.exe`. The build and the installer include it.
- The installed goz service can give faster folder searches.

</details>

<details>
<summary><b>Files and archives</b></summary>

- New folder, rename, bulk rename, delete, cut, copy, paste, drag and drop, shortcuts and Undo (Ctrl+Z).
- A conflict sheet, and a transfer panel with details: the time left, a graph of the speed and the files that go now.
- A large copy is ready to use at once: you can open its files while the rest copies. *Settings > Files* turns it off.
- Fast copies of many files between local drives (Windows).
- Seeds (`:shrink`): a file that you also have in an archive, in a copy or as a download gives its space back. It keeps its name
  and size, and its content comes back when you open it. See [Seeds](docs/notes/seeds.md).
- Archives open as folders. Extract, test, create and change them. This needs the 7-Zip engine, which the MSVC
  build includes and the GCC build does not.

</details>

<details>
<summary><b>Folder sizes and cleanup</b></summary>

- Folder sizes in the list, and a Tree view that shows disk space as rectangles.
- Clean (`:clean`) finds caches, build output and old files, and removes the items that you select. Caches are deleted at once,
  and other items go to the Recycle Bin. It needs `ravager.exe`, which the build makes from `..\Ravager` with Go.
- Disks (`:disks`) shows your disks with their partitions, free space, health and temperature. Version 1.0.0 only looks at
  disks and does not change them.
- Compare and sync folders, find duplicate files, and add tags, colour labels and smart folders.

</details>

<details>
<summary><b>Media and documents</b></summary>

- Video posters, watch history and Continue watching.
- A library (`:library`) of the films, series and music in the folders that you choose.
- Play in mpv, VLC or Conqueror Player, which has an audio visualiser. Conqueror Player needs `libmpv-2.dll`. The
  others need an installed player.
- To save a local song as an MP4, choose a style in Conqueror Player under Options > Visualizer.
  Right-click the visualiser, choose Export, then choose the video quality (or Vertical, for a phone) and a new file name.
  Keep the player open until the export ends. The video includes the full song and the visualiser settings you chose.
  The player uses GPU encoding when available. The progress display shows which encoder is running.
- Swarm (Windows): up to 4 million particles make shapes and explode on the peaks of the song. Alt+S opens its settings.
- Make your own visualiser and share it as one `.cqvis` file. The guide is [docs/visualizer-sdk](docs/visualizer-sdk/README.md).
- Cover art for songs.
- Games (`:games`) shows your installed games, their size, their mods and saved games, and the play time. You can add
  a game by hand. Covers come from the Steam store, and a switch in Settings stops that.
- A video editor (`:edit`) that uses `ffmpeg.exe` and `ffprobe.exe`. The build includes them.
- A code editor (`:coder`) with syntax colours, find and replace in folders, a diff, a hex view and safe saves.
- The code editor and the preview have marks on the lines that are different from the last commit, also in the minimap.

</details>

<details>
<summary><b>Storage graph</b></summary>

- The used space over time for each folder, each drive and This PC, above the file list (Ctrl+Shift+U).
- A large view with folders, types, changes, a calendar, a log of what came and when, a forecast, limits and a CSV export.

</details>

<details>
<summary><b>Git</b></summary>

These features need Git.

- A Git column, the branch in the address bar, and a timeline of commits above the file list (Ctrl+Shift+G).
- Commit graph, diffs, file history, read-only snapshots and search.
- Rebase, cherry-pick, revert, a merge editor, stashes, remotes and worktrees. Reviews come from GitHub, GitLab
  and Forgejo.

</details>

<details>
<summary><b>Remote locations and downloads</b></summary>

These features need `ConquerorRemote.exe`, which the build makes with Rust (`cargo`).

- SFTP, FTP, WebDAV, S3 and phones (ADB, MTP) as folders in tabs.
- The Conqueror network: paired devices, encrypted transfers, shared folders and sync.
- A download manager (`:download`). It needs aria2 for files and torrents, and yt-dlp for video pages.

</details>

<details>
<summary><b>Automation and extensions</b></summary>

- Rules in YAML with triggers, Lua scripts, a dry run, a run log and Undo.
- Plugins in Lua that add commands, columns, previews and sidebar sections after your review.
- Workspaces (`:workspace`) and a portable mode (`:portable`).

</details>

<details>
<summary><b>Windows integration and safety</b></summary>

- An optional default file manager setting that opens folders in Conqueror.
- An optional setting that shows Conqueror in place of the Open and Save windows of other apps. Some apps keep the
  Windows version. See [the list](docs/notes/file-dialogs.md).
- A terminal pane and a file hash sheet (MD5, SHA-1, SHA-256).
- The names of processes that lock a file, an elevated helper for one operation, the Recycle Bin and previous
  versions.
- Folder colours, emblems and your own folder pictures.

Conqueror keeps settings, tabs and history in `%LOCALAPPDATA%\Conqueror\state.db`.

</details>

## Build

You need CMake 3.24 or later, and either Visual Studio 2022 (MSVC) or MinGW-w64 GCC with Ninja. [Bare](https://github.com/CoolNinja2009/Bare) is
expected next to this folder, and [Ravager](https://github.com/CoolNinja2009/ravager) too for Clean. If Bare is not there, pass `-DBARE_DIR=<path>`. The build of Bare downloads SDL3.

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

The first configure downloads ripgrep, ffmpeg (a 171 MB zip) and goz. The MSVC build also downloads and builds
7-Zip.

| Option | Effect |
|---|---|
| `-DSPLORER_ARCHIVES=OFF` | Build without the archive engine |
| `-DSPLORER_SHIP_FFMPEG=OFF` | Download and ship no ffmpeg |
| `-DSPLORER_SHIP_RG=OFF` | Leave ripgrep out |

[build.md](docs/notes/build.md) has all other options and the icon steps.

To make a setup program, install [NSIS](https://nsis.sourceforge.io) 3 and run `tools\make_installer.ps1`. See
[the installer](docs/notes/build.md#the-installer) for its options and silent use.

For other systems, see [Linux](docs/notes/linux.md) and [macOS](docs/notes/macos.md).

### Tests

```powershell
ctest --test-dir build-msvc -C Release
```

[testing.md](docs/notes/testing.md) describes the tests, the fixtures, the measurements and the visual checks.

### Repository layout

| Path | Contents |
|---|---|
| `src/` | The C source of the app. `ui_*.c` files draw and handle input. |
| `src/plat/` | All Windows code, and the macOS code. See [the platform layer](docs/notes/platform-layer.md). |
| `src/arc/`, `src/ed/`, `src/play/`, `src/vedit/` | Archive worker, editor core, player and video editor core |
| `remote/` | `ConquerorRemote.exe` (Rust), the only process with sockets |
| `context/` | A separate command line profiler (Rust) |
| `cmake/`, `tools/` | Build parts, the installer, and scripts |
| `tests/` | Tests |
| `res/`, `third_party/` | Icons and third-party files |
| `docs/notes/` | Technical notes |

## Licence

AGPL-3.0-or-later. See [LICENSE](LICENSE). [THIRD_PARTIES.md](THIRD_PARTIES.md) lists the third-party components.
