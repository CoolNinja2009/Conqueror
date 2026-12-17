# Third parties

Conqueror is AGPL-3.0-or-later. It builds on the components below; their licences apply to their code.

## Used now

| Component | What for | Licence | Where |
|---|---|---|---|
| [Bare](../Bare) | The UI framework: layout, text, glass, animation, input | MIT | `../Bare` (`BARE_DIR`) |
| [SDL 3](https://libsdl.org/) | Window, input, GPU (through Bare) | zlib | fetched by Bare's build |
| [stb](https://github.com/nothings/stb) (stb_image, stb_truetype, ...) | Image decoding, font rasterising (through Bare) | MIT or public domain | in Bare |
| [Inter](https://rsms.me/inter/), [JetBrains Mono](https://www.jetbrains.com/lp/mono/) | Bare's built-in fonts (JetBrains Mono shows text previews) | SIL Open Font License 1.1 | in Bare |
| Rust crates of `ConquerorRemote.exe`: [tokio](https://tokio.rs/), [snow](https://github.com/mcginty/snow) (Noise), [argon2](https://github.com/RustCrypto/password-hashes), [chacha20poly1305](https://github.com/RustCrypto/AEADs), [russh](https://github.com/Eugeny/russh), [rustls](https://github.com/rustls/rustls) with ring, [reqwest](https://github.com/seanmonstar/reqwest), [spake2](https://github.com/RustCrypto/PAKEs) (guest codes), [serde_json](https://github.com/serde-rs/json) (LocalSend), [windows](https://github.com/microsoft/windows-rs) and their dependencies | The remote locations process and the Conqueror network | MIT, Apache-2.0, BSD, ISC and other permissive licenses (each crate in the notice file); `cargo deny` checks them against `remote/deny.toml` | crates.io, pinned by `remote/Cargo.lock`. `tools/rust_notices.ps1` writes `licenses/Rust crates (ConquerorRemote).txt` for the installer |
| Visual C++ runtime (`vcruntime140.dll`) | The C runtime the MSVC build imports, shipped next to the .exe by the installer | Microsoft Visual Studio redistributable terms | from the Visual Studio install |
| [NSIS](https://nsis.sourceforge.io/) | The installer's wizard and its uninstaller (through CPack) | zlib (installer stub) | installed separately to build it |
| [SQLite](https://sqlite.org/) 3.54.1 | Saved state: settings now; pins, tabs, views and history next | Public domain (no notice required) | fetched by CMake, checked against sqlite.org's SHA3-256 |
| [libyaml](https://github.com/yaml/libyaml) 0.2.5 | Reading rules files | MIT | fetched by CMake (official release, checked against its published SHA-256), built into Conqueror.exe (the event parser only), with `licenses/libyaml.txt` |
| [Lua](https://www.lua.org/) 5.4.9 | Lua scripts in rules | MIT | fetched by CMake (official release, checked against the SHA-256 on lua.org), built into Conqueror.exe without the io, os, package and debug libraries, with `licenses/Lua.txt` |
| [tree-sitter](https://github.com/tree-sitter/tree-sitter) 0.27.3 | The code editor: syntax trees for highlights and symbols (the C library `lib/src/lib.c` only) | MIT | fetched by CMake (the tag archive `v0.27.3.tar.gz`), checked against its SHA-256 (no published digest; the hash was found at the first fetch and checked with certutil), built into the editor core, with `licenses/tree-sitter.txt` |
| tree-sitter grammars: [C](https://github.com/tree-sitter/tree-sitter-c) 0.24.2, [C++](https://github.com/tree-sitter/tree-sitter-cpp) 0.23.4, [JSON](https://github.com/tree-sitter/tree-sitter-json) 0.24.8, [Markdown](https://github.com/tree-sitter-grammars/tree-sitter-markdown) 0.5.4 (block and inline), [Python](https://github.com/tree-sitter/tree-sitter-python) 0.25.0, [JavaScript](https://github.com/tree-sitter/tree-sitter-javascript) 0.25.0, [Rust](https://github.com/tree-sitter/tree-sitter-rust) 0.24.2, [Bash](https://github.com/tree-sitter/tree-sitter-bash) 0.25.1, [YAML](https://github.com/tree-sitter-grammars/tree-sitter-yaml) 0.7.2, [Lua](https://github.com/tree-sitter-grammars/tree-sitter-lua) 0.5.0 | The code editor: one parser for each language, with its highlight and symbol queries | MIT (each grammar) | fetched by CMake, checked against its SHA-256: the release asset `tree-sitter-<name>.tar.gz` (the hash is the digest that GitHub shows for the asset, also checked with certutil); for JSON, the asset `tree-sitter-json.tar.xz` and for C++, the tag archive (no published digest; checked with certutil). Built into the editor core, with `licenses/tree-sitter-<name>.txt` (one file for both Markdown grammars) |
| [PCRE2](https://github.com/PCRE2Project/pcre2) 10.50 | The code editor: regular expressions in find, replace and folder search (8-bit, Unicode on, JIT off) | BSD-3-Clause WITH PCRE2-exception | fetched by CMake (the release `pcre2-10.50.tar.gz`), checked against its SHA-256 (the digest that the GitHub release page shows, also checked with certutil), built into the editor core, with `licenses/PCRE2.txt` |
| [LibVLC](https://www.videolan.org/vlc/libvlc.html) 3.0 (tested with 3.0.24) | Playback in ConquerorVLC.exe | LGPL-2.1-or-later (VLC's plugins: mostly LGPL, some GPL) | loaded at run time from an installed VLC; shipped in `vlc/`, unchanged with its `COPYING.txt`, only when built with `SPLORER_VLC_RUNTIME` |
| [mpv](https://mpv.io/) (libmpv 2, the shinchiro build `mpv-dev-x86_64-20261208-git-afd386480c`) | Playback in Conqueror Player (`src/play`) and the frames for scrubbing video tiles; loaded at run time | GPL-2.0-or-later (this build) | `libmpv-2.dll` shipped unchanged next to ConquerorPlayer.exe by the installer's Conqueror Player option (on by default), with `licenses/mpv/` (`LICENSE.GPL`, `Copyright`, `SOURCE.txt`: where its source is); built from `SPLORER_LIBMPV_DIR` |
| [ripgrep](https://github.com/BurntSushi/ripgrep) 16.0.0 | Searching inside files (`rg.exe`, run as a child process) | MIT or Unlicense | fetched by CMake (official Windows release, checked against its published SHA-256), shipped unchanged next to Conqueror.exe with `licenses/ripgrep/` (`COPYING`, `LICENSE-MIT`, `UNLICENSE`) |
| [7-Zip](https://www.7-zip.org/) 26.06 | Archives: `7z.dll` (the Format7zF bundle), loaded only by the archive worker `ConquerorArc.exe` | LGPL-2.1-or-later, with the unRAR license restriction; some parts BSD 3-clause or BSD 2-clause | source package `7z2606-src.tar.xz` fetched by CMake (checked against its SHA-256) and built unchanged with 7-Zip's own makefiles; `7z.dll` shipped next to Conqueror.exe with `licenses/7-zip/` (`License.txt`, `copying.txt`, `unRarLicense.txt`, `readme.txt`) |
| [FFmpeg](https://ffmpeg.org/) n8.1.3-1018-g945159fc5b (the [BtbN FFmpeg-Builds](https://github.com/BtbN/FFmpeg-Builds) release `ffmpeg-n8.1.3-1018-g945159fc5b-win64-lgpl-8.1`, tag `autobuild-2026-11-30-12-45`) | The video editor (`:edit`): `ffmpeg.exe` and `ffprobe.exe`, run as child processes to read, cut, join and export video | LGPL-3.0-or-later (this build has `--enable-version3`, and no `--enable-gpl` or `--enable-nonfree`); FFmpeg's own code is LGPL-2.1-or-later; the libraries linked into the build keep their own licenses | fetched by CMake, checked against the SHA-256 of the release's `checksums.sha256`, shipped unchanged next to Conqueror.exe with `licenses/ffmpeg/` (`LICENSE.txt` from the zip, `COPYING.GPLv3`, `SOURCE.txt`: where its source is and where the source of each LGPL library is, `NOTICES.md`: the list of the libraries linked into the build, with the version, the license and the source of each, and `notices/`: the copyright lines, the license text and the patent license of each library, from `third_party/ffmpeg/`); `SPLORER_FFMPEG_DIR` names another build; `SPLORER_SHIP_FFMPEG=OFF` leaves it out. Without the bundled programs, Conqueror uses an ffmpeg on PATH |
| mpv's `client.h` | The libmpv API Conqueror compiles against | ISC | `third_party/mpv/client.h` |
| [mpv](https://mpv.io/) (mpv.exe) | Tracked playback in an mpv the user installed (or winget installed from the get-a-player sheet) | GPL-2.0-or-later or LGPL-2.1-or-later, depending on the build | installed by the user, not shipped |

From the system, not redistributed: Segoe UI and Segoe Fluent Icons (Segoe MDL2 Assets on older
Windows) are loaded from `%WINDIR%\Fonts` at run time. File icons, type names and thumbnails come from
the Windows shell.

Build and development only, not shipped: CMake, Ninja, MSVC or MinGW-w64, Python with
[Pillow](https://python-pillow.org/) (HPND licence) for `tools/make_icon.py` and `tools/make_installer_art.py`. FFmpeg
is shipped now (see the table). The development tools also use an ffmpeg to inspect recordings.

## Planned (from PRODUCT_SPEC.md)

These aren't in the code yet. Their notices go here, and into the installer, when they are.

| Component | What for | Licence |
|---|---|---|
| [goz](https://github.com/mustafaahci/goz) | Indexed filename search (NTFS metadata and change journal) | see upstream |
| [7-Zip](https://www.7-zip.org/) engine | Bundled archive manager: browse, extract, compress, test | LGPL-2.1 with BSD parts and the unRAR restriction |
