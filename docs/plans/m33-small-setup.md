# Milestone 33: a small setup program

**Goal:** the setup program is about 28 MB, not 144 MB. ffmpeg and libmpv are packed once, and a PC downloads them only when they change.

**Status:** design, 2026-12-31. It waits for the approval of the owner. No code is made.

## 1. Why

The setup program of 1.0.5 has 144 MB. Compressed sizes, measured on 2026-12-31 with LZMA and a dictionary of 8 MB:

| Part | Size |
|---|---|
| `ffmpeg.exe` and `ffprobe.exe` | 81 MB |
| `libmpv-2.dll` | 35 MB |
| All other files | 26 MB |

The media tools are ready-made programs of other projects, at fixed versions. Each release packs them again, and each update downloads them
again. The release job needs more than 3 minutes for the compression of the setup program.

**Goals**

- A normal update downloads only the programs of Conqueror.
- A media package is made one time for each version of the tool.
- An update never takes away media tools that work.

**Not in this milestone**

- Separate versions for our own programs. They share Bare and other code, and the build of `Conqueror.exe` is only about 75 seconds.
- Linux and macOS. Their packages stay as they are.
- Small updates (binary differences) of our programs.

**It is a failure when** a user without internet cannot install Conqueror, or when an update breaks the player or the thumbnails of videos.

## 2. Approaches

| Approach | For | Against |
|---|---|---|
| **Split the media (chosen by the owner)** | Setup and most updates are about 28 MB | New download code. A first install needs internet for the media tools |
| Shared ffmpeg only | About 35 MB less (estimate), no download code | Each update still downloads all media tools |
| A version for each program | The smallest updates | Mixed versions, many combinations to test, little time saved |

The next question was which program downloads the media tools:

| Approach | For | Against |
|---|---|---|
| **Conqueror (our choice)** | `plat_http`, SHA-256, resume and a retry exist already. One code path for install, update and repair | Setup must start it |
| The NSIS setup program | The user sees one progress bar | A new plugin, no resume, and no repair after setup |

## 3. The packages

- There are two packages: `ffmpeg` (`ffmpeg.exe`, `ffprobe.exe` and their DLLs) and `mpv` (`libmpv-2.dll`). Each has its license files and `SOURCE.txt`.
- ffmpeg changes to the build `win64-lgpl-shared` of the same BtbN release. Its two programs share their DLLs. The ZIP of BtbN is 82 MB, not 171 MB.
  We do not pack `ffplay.exe`, the headers and the documents.
- A package is a `.7z` file. `ConquerorArc.exe` unpacks it.
- Each package has its own GitHub release in our repository, with the tag `media-<name>-<version>`. The link of BtbN is not used by the app,
  because BtbN removes old builds. The release is never "latest". `update_read` ignores a tag that is not a version, so old copies of
  Conqueror do not see it. `tools/version.py` ignores it too.
- A public package never changes. New content gets a new tag. Packages stay online, because old versions of Conqueror need them.
- `cmake/media_packages.cmake` is the only list: name, address, size, SHA-256 of the package, and SHA-256 of each file. The build puts it into the programs.
- A new workflow, **Media**, makes a package from the fixed sources and publishes it. It runs by hand, only for a new version of a tool.
  Release never makes a package. It stops when a package of the list is not online or has a different SHA-256.

## 4. The files on the PC

- The packages go to `<app>\ffmpeg\` and `<app>\mpv\`. The DLLs of ffmpeg are then not next to `Conqueror.exe`.
- The file `package.txt` in each folder has the SHA-256 of its package. When it is equal to the list, nothing is downloaded.
- One new function finds a media tool, for all callers: `fs_find_tool` for ffmpeg and ffprobe, `vis_find_ffmpeg`, `mpvlib_load` and `player_find_mpv`.
  The order is: the variable (`CONQUEROR_FFMPEG` and so on), the package folder, the folder of the program (old layout), then `PATH` as today.
- `ffmpeg -i clip.mp4` in the address bar and in the terminal pane works also on a PC without an own ffmpeg. The address bar looks only in `PATH`, so this
  did not work before. Conqueror adds `<app>\ffmpeg` to the end of its own `PATH` at the start. Its child processes get it too, and an own ffmpeg stays first.
- The portable ZIP has the same two folders, complete. The build puts them there. A portable copy never downloads media tools.
- The build folder of a developer has the same layout, from the same packages or from `SPLORER_FFMPEG_DIR` and `SPLORER_LIBMPV_DIR`.

## 5. The download

`mediaget.c` is a model with one worker, without UI.

1. It compares `package.txt` with the list. `mpv` counts only when `ConquerorPlayer.exe` is installed. When a folder has no `package.txt`, it checks the
   SHA-256 of each program and DLL. When all are equal to the list, it writes `package.txt` and the missing license files, and downloads nothing.
2. It takes a lock, so only one process downloads. Other processes wait for the result.
3. It downloads to the state folder with `plat_http_stream`. A part of an earlier run continues.
4. It checks the SHA-256 of the package. A wrong file is deleted, and nothing is unpacked.
5. It unpacks to `<app>\ffmpeg.new` and checks each file.
6. It renames the old folder to `ffmpeg.old` and the new one to `ffmpeg`. When a program uses the old folder, it tries again at the next start.
7. It removes `ffmpeg.old`. After a crash between the renames, the next start completes or takes back the change.

The worker starts in three cases:

- At the end of setup, also of a silent update: `Conqueror.exe --get-media`, a hidden process that ends after the work.
- At the start of an installed Conqueror, after the first frame, when a package is missing or old.
- When the user presses Try again.

On a metered connection, the worker does not start the download by itself. The row in About then has the button Download. This needs a new call in
`plat_http.h` for the cost of the connection.

A failure waits for the next start or for the user. It never stops Conqueror and shows no dialog. The request goes only to GitHub and contains
only the version in the User-Agent, as the update check does. The switch for automatic updates does not stop it, because the
installed version needs these files.

## 6. Setup and updates

- The setup program has no media tools. The option "Conqueror Player" stays and installs `ConquerorPlayer.exe`.
- The page of the options says that setup downloads the video tools after the installation, with the size.
- **Update from 1.0.6 or older.** The uninstaller of the old version deletes `ffmpeg.exe`, `ffprobe.exe` and `libmpv-2.dll`. So setup first moves them to
  `ffmpeg\` and `mpv\`, and then runs the old uninstaller. libmpv has the same SHA-256 and needs no download, when its version did not change.
  The old ffmpeg works until the new package is there.
- **Later updates.** An update does not touch the two folders. The old tools stay in use until a new package is complete.
- A full uninstall removes the two folders, the `.new` and `.old` folders and a download that is not complete. It removes only names that the packages have.
- An install without internet is complete, except for the media tools. For such a PC, the user downloads the two packages on a different PC. The row in
  About has "Use a file" for them, with the same check of the SHA-256. The portable ZIP is the other way.
- Old tools can stay in use for a long time without internet. So new code must work with the package before it, and with the static ffmpeg of 1.0.6.
  When that is not possible, the list marks the package as necessary. Conqueror then does not use the old one.

## 7. What the user sees

- Settings > About gets one row, "Video tools": ready, the download with its progress, or the reason of a failure with Try again.
- When a user plays a file or opens the video editor during the download, the existing "no player" sheet and the editor say that the video tools
  are on their way, and show the progress. `ConquerorPlayer.exe` shows the same text in its window when it starts alone.
- Thumbnails of videos appear when ffmpeg is ready. Conqueror does not need a restart, so `posters.c` and the editor look for the tools again.
- The words follow `docs/notes/product-voice.md` and go into `docs/notes/about-wording.md`.

## 8. Tests

- `tests/test_mediaget.c` with a local server: a good package, a wrong SHA-256, a lost connection with resume, a full disk, two processes at once, a
  file in use, a folder without `package.txt`, a package from a file, and a stop after each step of the change.
- `tools/test_installer.ps1`: install without internet, install with a local server, update from 1.0.5 (the media tools are never gone), update
  without a new package (no download), full uninstall.
- `tools/ci/check_setup.ps1`: the setup program has no media tool, the portable ZIP has all of them, and the setup program is smaller than 40 MB.
- The tests of the video editor, thumbnails and the player with the shared ffmpeg. The start time of the shared `ffmpeg.exe` against the old one,
  because thumbnails start it many times.

## 9. Order of the work

1. Change to the shared ffmpeg and measure its package size and start time. Stop and tell the owner when it is slower in a way that a user sees.
2. The package folders and the one search function, still with all files in setup.
3. The Media workflow and the two packages. Publishing them needs a yes from the owner.
4. `mediaget.c`, its tests and the UI.
5. The change of setup, the upgrade path and the checks of Release.

Steps 1 and 2 can go into a release alone.

## 10. Decided here, not by the owner

- Conqueror downloads the packages, not NSIS.
- The packages are in our repository, not at BtbN and shinchiro.
- The portable ZIP stays complete (about 190 MB today, less with the shared ffmpeg).
- The rule "the program never downloads a tool at run time" in `m13-video-edit.md` and `cmake/vedit.cmake` ends for these two packages. Each has a fixed SHA-256.
- The download starts without a question, except on a metered connection. The page of setup tells about it before.
- The first update to this version downloads ffmpeg one more time, because the shared build is a different package.
