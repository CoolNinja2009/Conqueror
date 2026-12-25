# Conqueror

Conqueror is a file manager for Windows 11, written in C11 on the [Bare](../Bare) UI framework. It has tabs,
search, archives, a media player, a code editor and Git tools in one window, and there is a
[macOS preview](#macos-preview).

Conqueror also runs on [Linux](#linux). [PRODUCT_SPEC.md](PRODUCT_SPEC.md) gives the product requirements. The feature list below describes Windows.

## Appearances

You switch the appearance in the More menu of the dock, or with `:appearance`.

- **Liquid** (the default) has glass on the parts that float, and liquid in the glass shows how full the drive is. Home is a dashboard.
- **Normal** uses the layout of Windows 11 File Explorer.
- **Nexus** has a dark workspace, a storage gauge, folder tiles, file cards and an Inspect pane.

*Settings > Appearance* also has the themes Compact, Ember and Paper, and can save, import and export a theme file. See
[the Theme SDK](docs/theme-sdk/README.md).

Liquid and Normal follow the theme and accent colour of Windows. All three respect reduced motion and high
contrast.

## Install

The repository builds a setup program. You need the [build tools](#build) and [NSIS](https://nsis.sourceforge.io) 3.

1. Run this command in the Conqueror folder:

   ```powershell
   tools\make_installer.ps1
   ```

2. Run `build-msvc\Conqueror-<version>-setup.exe`.

Setup installs for the current user in `%LOCALAPPDATA%\Programs\Conqueror` and needs no administrator. Only the
optional goz search service and the optional firewall rule ask for one. On a new install, the option *Open
folders in Conqueror* is selected. See [the installer](docs/notes/build.md#the-installer) for all options,
silent use and signatures.

## Features

[features.md](docs/notes/features.md) describes each area with its keys and limits.

### Navigation and views

- Tabs that you drag between windows, split view, Back, Forward, Up, and the session from the last run.
- Drives that Windows can't open (for example APFS, HFS+, ext4, XFS and Btrfs) are in This PC and open in a tab, read-only. Windows asks for
  administrator rights first.
- Pinned folders, a folder tree, recent folders, This PC and saved folder views.
- Sidebar: groups that you can collapse, move and hide, with a row for each tool. *Settings > Sidebar* brings them back.
- Details, List, Content and thumbnail layouts, Group by, a column chooser and a Details pane.
- A preview pane (Alt+P). Document previews need Windows x64.
- Quick look (Space) for pictures, PDF and Office files, fonts, audio, archives and text. It includes a metadata
  editor and a batch picture converter.

### Commands and search

- The address bar takes paths, `%VARS%`, programs and `:` commands. Only Enter runs a command.
- A command palette (Ctrl+K) with all actions and their shortcuts.
- Search by name with filters, wildcards, regular expressions and ranks, in this folder, in selected folders or
  on all drives (This PC).
- Search inside files needs `rg.exe`. The build and the installer include it.
- The installed goz service can give faster folder searches.

### Files and archives

- New folder, rename, bulk rename, delete, cut, copy, paste, drag and drop, shortcuts and Undo (Ctrl+Z).
- A conflict sheet, and a transfer panel with details: the time left, a graph of the speed and the files that go now.
- Fast copies of many files between local drives (Windows).
- Seeds (`:shrink`): a file that you also have in an archive, in a copy or as a download gives its space back. It keeps its name
  and size, and its content comes back when you open it. See [Seeds](docs/notes/seeds.md).
- Archives open as folders. Extract, test, create and change them. This needs the 7-Zip engine, which the MSVC
  build includes and the GCC build does not.

### Folder sizes and cleanup

- Folder sizes in the list, and a Tree view that shows disk space as rectangles.
- Clean (`:clean`) finds caches, build output and old files, and moves the items that you select to the Recycle
  Bin. It needs `ravager.exe`, which the build makes from `..\Ravager` with Go.
- Compare and sync folders, find duplicate files, and add tags, colour labels and smart folders.

### Media and documents

- Video posters, watch history and Continue watching.
- A library (`:library`) of the films, series and music in the folders that you choose.
- Play in mpv, VLC or Conqueror Player, which has an audio visualiser. Conqueror Player needs `libmpv-2.dll`. The
  others need an installed player.
- Cover art for songs.
- Games (`:games`) shows your installed games, their size, their mods and saved games, and the play time. You can add
  a game by hand. Covers come from the Steam store, and a switch in Settings stops that.
- A video editor (`:edit`) that uses `ffmpeg.exe` and `ffprobe.exe`. The build includes them.
- A code editor (`:coder`) with syntax colours, find and replace in folders, a diff, a hex view and safe saves.
- The code editor and the preview have marks on the lines that are different from the last commit, also in the minimap.

### Storage graph

- The used space over time for each folder, each drive and This PC, above the file list (Ctrl+Shift+U).
- A large view with folders, types, changes, a calendar, a log of what came and when, a forecast, limits and a CSV export.

### Git

These features need Git.

- A Git column, the branch in the address bar, and a timeline of commits above the file list (Ctrl+Shift+G).
- Commit graph, diffs, file history, read-only snapshots and search.
- Rebase, cherry-pick, revert, a merge editor, stashes, remotes and worktrees. Reviews come from GitHub, GitLab
  and Forgejo.

### Remote locations and downloads

These features need `ConquerorRemote.exe`, which the build makes with Rust (`cargo`).

- SFTP, FTP, WebDAV, S3 and phones (ADB, MTP) as folders in tabs.
- The Conqueror network: paired devices, encrypted transfers, shared folders and sync.
- A download manager (`:download`). It needs aria2 for files and torrents, and yt-dlp for video pages.

### Automation and extensions

- Rules in YAML with triggers, Lua scripts, a dry run, a run log and Undo.
- Plugins in Lua that add commands, columns, previews and sidebar sections after your review.
- Workspaces (`:workspace`) and a portable mode (`:portable`).

### Windows integration and safety

- An optional default file manager setting that opens folders in Conqueror.
- An optional setting that shows Conqueror in place of the Open and Save windows of other apps. Some apps keep the
  Windows version. See [the list](docs/notes/file-dialogs.md).
- A terminal pane and a file hash sheet (MD5, SHA-1, SHA-256).
- The names of processes that lock a file, an elevated helper for one operation, the Recycle Bin and previous
  versions.
- Folder colours, emblems and your own folder pictures.

Conqueror keeps settings, tabs and history in `%LOCALAPPDATA%\Conqueror\state.db`.

## macOS preview

The preview has tabs, folder history, live refresh, search, copy, rename, Trash, Quick Look, media, and ZIP or 7z
creation and tests. Its limits:

- It has its own tab model. It does not load Windows sessions, settings or saved views.
- It has no other Windows workspaces, archive browsing, transfer queue or Undo, and most commands are absent.
- Large folder reads and copies can block the window.
- Play needs a separate install of mpv or VLC 3. A double-click uses the default app.

Use macOS 14 or later, the Xcode command line tools, CMake 3.24 or later and Bare in `../Bare`. Run these commands
from the Conqueror folder on a Mac.

```sh
cmake -S . -B build-mac -DCMAKE_BUILD_TYPE=Release -DCMAKE_OSX_ARCHITECTURES="x86_64;arm64"
cmake --build build-mac -j 4
ctest --test-dir build-mac --output-on-failure
cmake --build build-mac --target mac_dmg
open build-mac/Conqueror.app
```

The app uses Bare on Metal. A native window works on a virtual machine without Metal. It adds a menu bar, drag and
drop and Quick Look thumbnails. Command+T opens a tab, Command+L goes to the address and Command+F searches. See
[the macOS build notes](docs/notes/build.md#macos) for the window choice, options and releases.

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
| Disk manager: format, label, mount, create, delete, resize, repair | `udisks2`, and the tools of each file system: `e2fsprogs`, `dosfstools`, `exfatprogs`, `btrfs-progs`, `xfsprogs`, `f2fs-tools`, `ntfs-3g` |
| Disk manager: clone, restore and compare | `pkexec` (not in the AppImage), and `e2fsprogs` for an ext file system that becomes larger |
| Disk manager: clone of the system disk, and restore of an old backup | `partclone`, `sfdisk` (in `util-linux` or `fdisk`) and `pkexec` |
| Use a large copy right away | `fuse3` (`fusermount3`) and `/dev/fuse`. Without them, the copy is an ordinary copy |
| Saved passwords | a Secret Service, for example GNOME Keyring (tested) or KDE Wallet (not tested) |

Differences from Windows:

- There are no preview handlers of other programs, no shell menu, no previous versions, no cloud marks and no VLC.
- The Open and Save dialogs of other apps stay as they are.
- Properties shows the permissions, and "Open with" is a sheet of Conqueror.
- Windows shares (`smb://`) and phones through MTP: mount them with the system. Then they are in the sidebar. SFTP, FTP, WebDAV, S3 and
  ADB are the same as on Windows.
- A hidden item has a dot before its name. A delete goes to the trash of the desktop.
- The disk manager does not move partitions. Its bar shows the disks of a RAID, an LVM group and a btrfs with more than one disk only for reading. "RAID and volumes" (`:disks volumes`) changes them, with `mdadm`, `lvm2`, `btrfs-progs` or the ZFS tools.
  Linux possibly cannot mount an NTFS partition after a new size, until Windows examined it at its next start.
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
expected next to this folder. If it is not, pass `-DBARE_DIR=<path>`. The build of Bare downloads SDL3.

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

## Tests

```powershell
ctest --test-dir build-msvc -C Release
```

[testing.md](docs/notes/testing.md) describes the tests, the fixtures, the measurements and the visual checks.

## Repository layout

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
