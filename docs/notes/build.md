# Build and installer in detail

[README.md](../../README.md#build) has the build commands. This note tells what the build does and how to change
it.

## Tools and compilers

- CMake 3.24 or later.
- Visual Studio 2022 (MSVC) or MinGW-w64 GCC with Ninja.
- [Bare](../../../Bare) next to the Conqueror folder, or `-DBARE_DIR=<path>`. The build of Bare downloads SDL3.
- Rust (`cargo`) for `ConquerorRemote.exe` (remote locations, the Conqueror network and downloads). Without it,
  CMake shows a warning and does not build that program. `cargo deny` and `cargo audit` check its dependencies
  when they are installed. `-DCONQUEROR_REMOTE_AUDIT=OFF` turns the check off.
- Go and the Ravager source in `..\Ravager` for `ravager.exe` (the Clean screen). `-DSPLORER_RAVAGER_DIR=<folder>`
  selects a different source folder. `-DSPLORER_RAVAGER_EXE=<path>` uses a built program, and then Go is not
  necessary. Without all of these, the Clean screen says that the program is not there.

Both compilers build without warnings at `/W4` and `-Wall -Wextra -Wpedantic -Wshadow`.

Windows paths stay UTF-16 (wide Win32 APIs) and change to UTF-8 only at the boundary of the Bare UI.

## Developer tools

`-DCONQUEROR_DEV_TOOLS=ON` (the default) builds the developer tools, the sample data for captures and the variables
that put a test program in the place of the disk engine (`docs/notes/disks-protocol.md`).
`tools\make_installer.ps1` sets it to `OFF`. The build folder keeps the value. To develop in the same folder,
configure it again with `ON`.

## Source paths in the programs

No program holds a folder of the computer that built it, because a full path gives the user name of that person.
`cmake/source_paths.cmake` removes the folders from `__FILE__` (`/d1trimfile`, `-ffile-prefix-map`) and from the
Rust programs (`--remap-path-prefix`). The test `source_paths` reads each program of a Release build and fails when a
folder is in one of them. A new program needs its name in the call of `conqueror_source_paths_test`. A build folder
from before this change rebuilds all code once.

## 7-Zip

The MSVC build downloads the source of 7-Zip 26.06 and builds `7z.dll` with the makefiles of 7-Zip. The C++ tools
of Visual Studio give `nmake` and `ml64` for this. The first build of `7z.dll` takes some minutes. The source and
the built `7z.dll` stay in `.deps\7zip-26.06` (`SPLORER_DEPS_CACHE`). All build folders share it, so a new build
folder downloads and builds 7-Zip again only when you remove that folder. `-DSPLORER_ARCHIVES=OFF` builds without
the archive engine. This is the default with GCC.

## ripgrep

CMake downloads the pinned Windows release of ripgrep (16.0.0) and checks its SHA-256 (see `CMakeLists.txt`).
The build puts `rg.exe` next to `Conqueror.exe`. `-DSPLORER_SHIP_RG=OFF` leaves it out.

## ffmpeg

The video editor (`:edit`) runs `ffmpeg.exe` and `ffprobe.exe`. The first configure downloads one LGPL ffmpeg
build of BtbN FFmpeg-Builds at a fixed release and checks its SHA-256 (see `cmake/vedit.cmake`). The zip is
82 MB, and it is approximately 200 MB when extracted.

- The files stay in `.deps\ffmpeg-n8.1.3-lgpl-shared` (`SPLORER_DEPS_CACHE`), which all build folders share.
- The build copies the two programs and their DLLs (approximately 168 MB) to the folder `ffmpeg` next to `Conqueror.exe`.
- `-DSPLORER_FFMPEG_DIR=<folder>` uses a different build. The folder has `bin\ffmpeg.exe`, `bin\ffprobe.exe`,
  their DLLs and `LICENSE.txt`.
- `-DSPLORER_SHIP_FFMPEG=OFF` downloads nothing and ships no ffmpeg.
- Without the bundled programs, Conqueror uses `CONQUEROR_FFMPEG`, or else an ffmpeg on PATH.

## Conqueror Player

The build copies `libmpv-2.dll` from `SPLORER_LIBMPV_DIR` (default `../libmpv`, the build of shinchiro) into the folder `mpv`. Without
the file, the portable ZIP and the build folder can't play videos. An installed copy downloads it.

In a Git worktree, the folders next to the checkout are not there. Give their paths, or the portable ZIP has no libmpv and the setup program no cleaner,
and no error tells you: `-DBARE_DIR=<path> -DSPLORER_LIBMPV_DIR=<path> -DSPLORER_RAVAGER_DIR=<path>`. The build folder keeps them.

## VLC

To ship LibVLC with the app, configure with `-DSPLORER_VLC_RUNTIME=<the folder from vlc-3.0.x-win64.zip>`. Its
DLLs, plugins and licence go to `bin/vlc`, the build makes `plugins.dat` there, and the installer includes them.

## The app icon

The sources of the app icons are SVG files in `res/icon/`: `graphite.svg`, `amber.svg` and `teal.svg`. To change
the artwork:

1. Edit the SVG files.
2. Run `python tools/make_icon.py`.
3. Configure the build again.

The script needs Pillow, and `rsvg-convert` or ImageMagick to draw the SVG files. It writes `res/Conqueror.ico`,
`res/Conqueror-amber.ico` and `res/Conqueror-teal.ico`, which are in the repository. It also makes
`res/brand.png`, `res/brand-amber.png` and `res/brand-teal.png` on your PC, for the picture beside the wordmark.
In a clean checkout, the wordmark uses a glyph until the script makes the `.png` files.

## The installer

```powershell
tools\make_installer.ps1
```

The script builds the Release app with MSVC and packs it with CPack and NSIS 3 into
`build-msvc\Conqueror-<version>-setup.exe`. Install [NSIS](https://nsis.sourceforge.io) first.
At its end, `tools\make_portable.ps1` makes `Conqueror-<version>-portable.zip` from the same files.

- `-Build <build folder>` uses a different build folder.
- The installer includes ripgrep. `-Rg <path to rg.exe>` includes a different one. Its licence files must be next
  to it, as in the release zip of ripgrep. `-DSPLORER_SHIP_RG=OFF` leaves ripgrep out.
- Setup has no ffmpeg and no libmpv, only their licenses. An installed Conqueror downloads them (`docs/plans/m33-small-setup.md`).
  `cmake/media_packages.cmake` has the packages, and `docs/notes/ci.md` tells how to make a new one.
- The portable ZIP has both in the folders `ffmpeg` and `mpv`, because a portable copy downloads nothing.
- The setup program must be smaller than 40 MB (`tools/ci/check_setup.ps1`).
- To test the download with the real packages, put them into `<build folder>\media` and run `python tools\test_media.py <build folder>`.
  `python tools\test_setup_media.py` tests what setup and the uninstaller do with them.

### What setup does

- **For one user.** Setup needs no administrator rights. Only the goz service and the firewall rule ask for one.
  It installs to `%LOCALAPPDATA%\Programs\Conqueror` and writes registry entries only in HKCU, including an entry
  in *Settings > Apps > Installed apps*.
- **Pages.** Welcome, License (shown, with no step to accept), Options, Folder, Install, and Finish with *Open
  Conqueror*.
- **Checks.** Setup stops on 32-bit Windows, on Windows older than 10, and on "N" editions without the Media
  Feature Pack. It does not update or uninstall while Conqueror is open.
- **Updates** go into the folder of the last install. An update first runs the uninstaller of the earlier version
  in place, so files that only that version had are removed. Files that you put in the folder stay.
- **Uninstall** deletes only the files that setup copied, and then the folder if it is empty.
- **Silent use.** `/S`, and `/D=<folder>` (last) for the folder. The uninstaller also takes `/S`.

### Options

| Option | Default |
|---|---|
| Open folders in Conqueror | On for a new install. An update keeps your choice. |
| Conqueror Player | On |
| Play audio files in Conqueror Player | On. It needs Conqueror Player. |
| Fast search service (goz) | Off |
| Allow Conqueror network through the firewall | Off |
| Open archives with Conqueror | Off |
| Start menu shortcut | On |
| Desktop shortcut | Off |

- **Conqueror Player** puts `ConquerorPlayer.exe` next to `Conqueror.exe`, with the licence of mpv and where its source is.
  Conqueror then downloads `libmpv-2.dll` into the folder `mpv`. Without this option, Play uses mpv or VLC if one is there, or else a sheet offers
  an install.
- **Audio files.** If you selected another app for an audio type in Windows, setup offers to open Default apps.
- **goz.** Setup puts `gozd.exe` in `goz\` and runs `gozd install`. This asks for an administrator, copies the
  program to `C:\Program Files\goz` and registers the `goz` service. If you say no, Conqueror reads the folders.
  An update keeps the option on while the service is installed, and does not ask again for the same goz version. A
  silent setup never asks. The uninstaller asks whether to remove the service too (a silent uninstall keeps it).
  CMake downloads the pinned release of goz and checks its SHA-256 (`cmake/packaging.cmake`, in `.deps`).
  `-DSPLORER_GOZ=OFF` leaves the option out.
- **Firewall.** The rule lets other computers on your private networks find this PC and send files to it. A silent
  setup does not add it. Without the rule, Windows asks the first time that you use the Conqueror network.
- **Archives.** The option adds the `Conqueror.Archive` type to `OpenWithProgids` of `.zip`, `.7z`, `.rar`,
  `.tar`, `.gz`, `.tgz`, `.bz2`, `.xz`, `.zst` and `.cab` under `HKCU\Software\Classes`. Your default apps do not
  change. An update without the option, and the uninstaller, remove these entries.

### Contents

The package has the app and its helpers, `vcruntime140.dll` (a clean Windows does not have it), the licence, and
the notices of the third-party components in `licenses\`. Examples are Bare, SDL3, stb, Inter, JetBrains Mono,
tree-sitter, each tree-sitter grammar and PCRE2.

### Signatures

Signatures are optional. Configure with `-DSPLORER_SIGN_SHA1=<thumbprint>`, the thumbprint of a code-signing
certificate in the Windows certificate store. CPack then signs the programs of Conqueror, and NSIS signs the setup
program and its uninstaller, with `signtool` from the Windows SDK. `-DSPLORER_SIGN_TIMESTAMP=<url>` sets the time
stamp server (default `http://timestamp.digicert.com`). No password goes on a command line.

### The wizard

The wizard is `cmake/NSIS.template.in`, which replaces the all-users template of CPack. When CMake configures,
`tools/make_installer_art.py` draws its pictures from the app icon. This needs Pillow. Without Pillow, the wizard
uses the pictures of NSIS.

## macOS

[macos.md](macos.md) has the commands. The default build downloads the pinned versions of
SDL, stb, ripgrep and the source of 7-Zip.

- Use `CONQUEROR_NATIVE=1 build-mac/Conqueror.app/Contents/MacOS/Conqueror "$folder"` to select the native window
  for one run.
- Use `:appearance normal` or `:appearance liquid` and restart to save the choice.
- For the core tests alone, configure a separate build with `-DCONQUEROR_CORE_ONLY=ON`. It does not need Bare.
- For an app build without the bundled tools or the DMG target, set `-DCONQUEROR_MAC_HELPERS=OFF`.
- The default DMG has an ad hoc app signature for local tests. It is not a public release.
- For a release, set `DEVELOPER_ID_APPLICATION` to a signing identity and `NOTARY_PROFILE` to a Keychain profile
  before the `mac_dmg` step. The script signs the helpers and the app, signs the disk image, sends it to Apple, and
  staples and checks the ticket. Use Xcode with `notarytool` and `stapler` for this step.
- `-DCONQUEROR_UPDATE_URL=https://example.invalid/version.json` shows the format of a release feed. Replace the
  example URL with a real HTTPS endpoint that returns `{"version":"0.2.1"}`. Only the *Check for updates* command
  reads it. The app does not download or install a release.

[macos-port.md](macos-port.md) lists the Windows calls and their macOS equivalents.
