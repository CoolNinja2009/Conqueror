# Third parties

Conqueror is AGPL-3.0-or-later. It builds on the components below; their licences apply to their code.

## Used now

| Component | What for | Licence | Where |
|---|---|---|---|
| [Bare](../Bare) | The UI framework: layout, text, glass, animation, input | MIT | `../Bare` (`BARE_DIR`) |
| [SDL 3](https://libsdl.org/) | Window, input, GPU (through Bare) | zlib | fetched by Bare's build |
| [stb](https://github.com/nothings/stb) (stb_image, stb_truetype, ...) | Image decoding, font rasterising (through Bare) | MIT or public domain | in Bare |
| [Inter](https://rsms.me/inter/), [JetBrains Mono](https://www.jetbrains.com/lp/mono/) | Bare's built-in fonts (JetBrains Mono shows text previews) | SIL Open Font License 1.1 | in Bare |
| Visual C++ runtime (`vcruntime140.dll`) | The C runtime the MSVC build imports, shipped next to the .exe by the installer | Microsoft Visual Studio redistributable terms | from the Visual Studio install |
| [NSIS](https://nsis.sourceforge.io/) | The installer's wizard and its uninstaller (through CPack) | zlib (installer stub) | installed separately to build it |
| [SQLite](https://sqlite.org/) 3.54.1 | Saved state: settings now; pins, tabs, views and history next | Public domain (no notice required) | fetched by CMake, checked against sqlite.org's SHA3-256 |
| [LibVLC](https://www.videolan.org/vlc/libvlc.html) 3.0 (tested with 3.0.24) | Playback in ConquerorVLC.exe | LGPL-2.1-or-later (VLC's plugins: mostly LGPL, some GPL) | loaded at run time from an installed VLC; shipped in `vlc/`, unchanged with its `COPYING.txt`, only when built with `SPLORER_VLC_RUNTIME` |
| [mpv](https://mpv.io/) (libmpv 2, the shinchiro build `mpv-dev-x86_64-20261208-git-afd386480c`) | Playback in Conqueror Player (`src/play`) and the frames for scrubbing video tiles; loaded at run time | GPL-2.0-or-later (this build) | `libmpv-2.dll` shipped unchanged next to ConquerorPlayer.exe by the installer's Conqueror Player option (on by default), with `licenses/mpv/` (`LICENSE.GPL`, `Copyright`, `SOURCE.txt`: where its source is); built from `SPLORER_LIBMPV_DIR` |
| [ripgrep](https://github.com/BurntSushi/ripgrep) 16.0.0 | Searching inside files (`rg.exe`, run as a child process) | MIT or Unlicense | fetched by CMake (official Windows release, checked against its published SHA-256), shipped unchanged next to Conqueror.exe with `licenses/ripgrep/` (`COPYING`, `LICENSE-MIT`, `UNLICENSE`) |
| [7-Zip](https://www.7-zip.org/) 26.06 | Archives: `7z.dll` (the Format7zF bundle), loaded only by the archive worker `ConquerorArc.exe` | LGPL-2.1-or-later, with the unRAR license restriction; some parts BSD 3-clause or BSD 2-clause | source package `7z2606-src.tar.xz` fetched by CMake (checked against its SHA-256) and built unchanged with 7-Zip's own makefiles; `7z.dll` shipped next to Conqueror.exe with `licenses/7-zip/` (`License.txt`, `copying.txt`, `unRarLicense.txt`, `readme.txt`) |
| mpv's `client.h` | The libmpv API Conqueror compiles against | ISC | `third_party/mpv/client.h` |
| [mpv](https://mpv.io/) (mpv.exe) | Tracked playback in an mpv the user installed (or winget installed from the get-a-player sheet) | GPL-2.0-or-later or LGPL-2.1-or-later, depending on the build | installed by the user, not shipped |

From the system, not redistributed: Segoe UI and Segoe Fluent Icons (Segoe MDL2 Assets on older
Windows) are loaded from `%WINDIR%\Fonts` at run time. File icons, type names and thumbnails come from
the Windows shell.

Build and development only, not shipped: CMake, Ninja, MSVC or MinGW-w64, Python with
[Pillow](https://python-pillow.org/) (HPND licence) for `tools/make_icon.py` and `tools/make_installer_art.py`, and FFmpeg for inspecting
recordings.

## Planned (from PRODUCT_SPEC.md)

These aren't in the code yet. Their notices go here, and into the installer, when they are.

| Component | What for | Licence |
|---|---|---|
| [goz](https://github.com/mustafaahci/goz) | Indexed filename search (NTFS metadata and change journal) | see upstream |
| [7-Zip](https://www.7-zip.org/) engine | Bundled archive manager: browse, extract, compress, test | LGPL-2.1 with BSD parts and the unRAR restriction |
