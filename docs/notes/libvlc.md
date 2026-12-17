# LibVLC 3, the Windows helper and redistribution

Sources: VideoLAN's libVLC page (<https://www.videolan.org/vlc/libvlc.html>), the VLC 3.0.24 release page
(<https://www.videolan.org/vlc/releases/3.0.24.html>), the 3.0.24 win64/win32 download listings
(<https://get.videolan.org/vlc/3.0.24/win64/>, <https://get.videolan.org/vlc/3.0.24/win32/>), the VLC 3.0.24 source
tree headers on <https://code.videolan.org/videolan/vlc> (tag `3.0.24`), and the installed VLC runtime examined on
this PC. Conqueror's helper is `src/plat/win/apps/vlc_helper.c` (ConquerorVLC.exe); `src/player.c` launches and follows it.

## Version and how Windows builds and SDKs are published

- **Stable LibVLC major version: 3** (the development/preview major version is 4). LibVLC's version is tied to the
  VLC application version. Source: <https://www.videolan.org/vlc/libvlc.html> ("The current stable major version of
  libVLC is version 3").
- **VLC 3.0.24 "Vetinari"** is the 3.0.x release listed on <https://www.videolan.org/vlc/releases/3.0.24.html>.
- Windows builds are published as installers and archives under `get.videolan.org/vlc/<version>/win64/` and
  `/win32/`. The 3.0.24 listings contain `.exe`, `.msi`, `.7z`, `.zip` files and detached signatures/hashes (for
  example `vlc-3.0.24-win64.zip`, 82,765,861 bytes, and `vlc-3.0.24-win32.zip`, 81,365,541 bytes). The 3.0.24
  directory listings show no separate `sdk/` archive for Windows; the SDK headers are in the VLC source tag
  `3.0.24` under `include/vlc/` (for example `include/vlc/libvlc.h`, `libvlc_media.h`,
  `libvlc_media_player.h`, `libvlc_events.h`). The helper copies its prototypes and event constants directly from
  those 3.0.24 headers (`src/plat/win/apps/vlc_helper.c`), because the Windows runtime zip has no SDK folder. [Unconfirmed for
  older 3.0.x archives: some earlier VLC SDK zips may have included headers.]
- **Runtime files** in the VLC folder: `libvlc.dll`, `libvlccore.dll`, the `plugins/` directory tree,
  `plugins/plugins.dat`, and `COPYING.txt` (plus `AUTHORS.txt`, `NEWS.txt`, etc. in the full installer). The helper
  loads `libvlc.dll` with `LoadLibraryExW(..., LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS)`
  and looks for `libvlccore.dll` and `plugins/` beside it (`load_vlc` in `src/plat/win/apps/vlc_helper.c`). It refuses anything
  whose `libvlc_get_version()` does not start with `3.` because the event numbers, struct layouts and function
  attributes it declares are LibVLC 3.0's ABI.
- `plugins.dat` is the plugin cache produced by `vlc-cache-gen.exe` (present in the installed VLC folder). Conqueror's
  CMake, when configured with `-DSPLORER_VLC_RUNTIME=<VLC 3.0 folder>`, copies `libvlc.dll`, `libvlccore.dll`,
  `COPYING.txt` and `plugins/` to `bin/vlc` and runs `vlc-cache-gen.exe bin/vlc/plugins` to make
  `plugins/plugins.dat`. Source: `CMakeLists.txt` (`SPLORER_VLC_RUNTIME`); the installed VLC layout has
  `plugins/plugins.dat` beside the plugin DLLs. If `SPLORER_VLC_RUNTIME` is empty, the helper uses an installed VLC
  (`SOFTWARE\VideoLAN\VLC\InstallDir`, then `CONQUEROR_VLC_DIR`, or a `vlc` folder beside Conqueror).

## Events for media changes, time changes and end of playback

From `include/vlc/libvlc_events.h` at tag `3.0.24` (`enum libvlc_event_e` and `libvlc_event_t`):

- Event numbers (the helper defines the same values):
  - `libvlc_MediaPlayerMediaChanged = 0x100`
  - `libvlc_MediaPlayerPlaying = 0x104`
  - `libvlc_MediaPlayerPaused = 0x105`
  - `libvlc_MediaPlayerStopped = 0x106`
  - `libvlc_MediaPlayerEndReached = 0x109`
  - `libvlc_MediaPlayerEncounteredError = 0x10A`
  - `libvlc_MediaPlayerTimeChanged = 0x10B`
  - `libvlc_MediaPlayerLengthChanged = 0x111`
  - `libvlc_MediaPlayerESAdded = 0x114`, `libvlc_MediaPlayerESDeleted = 0x115`
- `libvlc_event_t` has `int type`, `void *p_obj`, and a union `u` with fields:
  `media_player_time_changed.new_time` (`libvlc_time_t`, milliseconds),
  `media_player_length_changed.new_length` (`libvlc_time_t`, milliseconds),
  `media_player_media_changed.new_media`, `media_player_es_changed.i_type/i_id`,
  `media_player_audio_volume.volume`, etc.
- Attach callbacks with `libvlc_media_player_event_manager(mp)` and
  `libvlc_event_attach(event_manager, event_type, callback, opaque)`. Callbacks run on LibVLC's threads; the helper's
  callback only posts a private window message (`WM_VLC`) to the UI thread, which handles the state change
  (`on_vlc` and `on_event` in `src/plat/win/apps/vlc_helper.c`).
- For `TimeChanged`, `libvlc_media_player_get_time()` returns milliseconds (or `-1` without media); for
  `LengthChanged`, `libvlc_media_player_get_length()` returns milliseconds (or `-1`). Source: 3.0.24
  `include/vlc/libvlc_media_player.h` declarations and comments for `libvlc_media_player_get_time`,
  `libvlc_media_player_set_time`, `libvlc_media_player_get_length`.
- The helper converts these into mpv's IPC event names so `src/player.c` follows both players identically:
  `property-change` for `time-pos`, `duration`, `pause`; `file-loaded` when opening; `seek` and `playback-restart`
  after seeks and the initial start position; `end-file` with `reason` `eof`, `error` or `quit`; `shutdown` when
  the helper window closes. (`open_at`, `seek_to`, `on_event`, `shut_down` in `src/plat/win/apps/vlc_helper.c`.)

## Setting the start time

- The VLC input option is `start-time` (float, seconds): defined in `src/libvlc-module.c` as
  `add_float("start-time", 0, START_TIME_TEXT, START_TIME_LONGTEXT, true)` with
  `START_TIME_LONGTEXT = "The stream will start at this position (in seconds)."` (tag `3.0.24`).
- Per-media options are set with `libvlc_media_add_option(media, ":start-time=<seconds>")` before
  `libvlc_media_player_set_media`/`play`, as documented for `libvlc_media_add_option` in `libvlc_media.h` ("add an
  option to the media ... reading/streaming options on a per-media basis"; options use the `:option` form listed in
  `vlc --long-help`). The helper does exactly this in `open_at`:
  `snprintf(opt, ..., ":start-time=%lld.%03lld", start_ms/1000, start_ms%1000)`.
- After playback starts, seeking uses `libvlc_media_player_set_time(mp, ms)` (`libvlc_media_player.h`: "Set the movie
  time (in ms). This has no effect if no media is being played. Not all formats and protocols support this."). The
  helper keeps `time_ms`/`length_ms`, clamps near-end seeks, and emits `seek`/`playback-restart` around it.
- Note `:start-time` applies at media open; LibVLC may report `TimeChanged` values before it reaches the start
  position. The helper waits until the clock is within 1.5 s of the requested start (or 3 s of playing) before
  emitting `playback-restart`, so Conqueror's `ready` gate does not save a 0:00 position as progress.

## Audio and subtitle track lists

From `include/vlc/libvlc_media_player.h` (3.0.24):

- `libvlc_track_description_t` has `int i_id; char *psz_name; struct libvlc_track_description_t *p_next;`.
- Audio: `libvlc_audio_get_track_description(mp)` returns the list (free with
  `libvlc_track_description_list_release`), `libvlc_audio_get_track(mp)` returns the current track id (`-1` when
  none), and `libvlc_audio_set_track(mp, i_id)` selects one. `libvlc_audio_get_volume`/`libvlc_audio_set_volume`,
  `libvlc_audio_get_mute`/`libvlc_audio_set_mute` cover volume.
- Subtitles: `libvlc_video_get_spu_description(mp)`, `libvlc_video_get_spu(mp)`,
  `libvlc_video_set_spu(mp, i_id)`; `libvlc_video_set_spu(mp, -1)` disables subtitles. The list is freed with
  `libvlc_track_description_list_release`.
- The helper snapshots up to `MAX_TRACKS` entries into `S.track_ids`/`S.track_n`, names tracks by `psz_name` or
  "Track N", builds right-click menus (`track_menu`, `choose_track`, `next_track` in `src/plat/win/apps/vlc_helper.c`), and
  reports the chosen name in its status strip.

## Fullscreen in the helper's own window

- LibVLC renders into a host window supplied with `libvlc_media_player_set_hwnd(mp, hwnd)`. The 3.0.24 header
  warns: **the HWND must have `WS_CLIPCHILDREN` in its style**. The helper creates its own top-level window and a
  child video window (`S.video`), sets that as the hwnd, and disables LibVLC's mouse and keyboard input with
  `libvlc_video_set_mouse_input(mp, 0)` and `libvlc_video_set_key_input(mp, 0)` so the helper's controls and keys
  receive input.
- LibVLC has no fullscreen API: the helper's `set_fullscreen(true)` saves `WINDOWPLACEMENT`, clears
  `WS_OVERLAPPEDWINDOW`, and calls `SetWindowPos` to the monitor rectangle from
  `GetMonitorInfoW(..., MONITOR_DEFAULTTONEAREST)`; leaving restores the placement and style. Controls in fullscreen
  are a separate layered, topmost, no-activate overlay window (`S.overlay`, `show_overlay`, `overlay_proc` in
  `src/plat/win/apps/vlc_helper.c`) at the bottom of the screen; it is shown on mouse movement or right-click menu and hides after
  `HIDE_MS`.
- The helper ignores LibVLC mouse/key input, so keys (Space/K, arrows, J/L, Home, Up/Down/wheel, M, A, S/V, F, Enter,
  Esc, Q) are handled in `on_key`; the right-click menu supplies audio/subtitle tracks, fullscreen and close.

## LGPL obligations when shipping `vlc/`

- **Licenses.** `libVLC` and `libvlccore` are LGPL-2.1-or-later: the header banners in `libvlc.h`,
  `libvlc_media.h`, `libvlc_media_player.h`, `libvlc_events.h` say "GNU Lesser General Public License ... version
  2.1 or later", and the LibVLC documentation introduction
  (<https://videolan.videolan.me/vlc/master/>) says libVLC and libvlccore are LGPLv2-or-later but "some plugins
  are under more restrictive licenses, such as GPLv3 (or later)". VideoLAN's legal page
  (<https://www.videolan.org/legal.html>) says most VideoLAN software is GPLv2 and that redistribution must comply
  with the license, including source availability; VLC's `COPYING.txt` is the GNU GPL v2 text. The plugin set is
  mixed: the installed 3.0.24 Windows `plugins/codec/` includes GPL-licensed encoder/codec plugins such as
  `libx264_plugin.dll`, `libx26410b_plugin.dll` and `libavcodec_plugin.dll` (VLC's official Windows build enables
  GPL FFmpeg/x264; [Unconfirmed for every individual plugin in this exact zip — verify each DLL's build configuration
  or VLC's source; `COPYING.txt` covers the distribution as a whole]).
- **What LGPL-2.1+ requires for libvlc/libvlccore.** Ship the license notices (LGPL-2.1 text and VLC's
  `COPYING.txt`/copyright notices), keep the library dynamically replaceable (the helper loads `libvlc.dll` at run
  time with `LoadLibraryExW`; do not rename or statically link it into Conqueror), state any modifications (there are
  none to VLC itself), and provide the corresponding source for the LGPL libraries (unmodified VLC 3.0.24 source is
  at <https://code.videolan.org/videolan/vlc> / the release tarball
  <https://get.videolan.org/vlc/3.0.24/vlc-3.0.24.tar.xz>).
- **GPL plugins.** Shipping the plugin folder unchanged includes GPL-licensed plugins. If Conqueror distributes
  those binaries, GPL v2/v3 obligations apply to those plugins and their corresponding source must be offered or
  shipped together with the notices (VideoLAN's legal page recommends accompanying the binaries with their source).
  Because Conqueror itself is AGPL-3.0-or-later, combining it with GPL-licensed plugins in one distributed work
  raises license-compatibility questions (AGPLv3 is compatible with GPLv3, not automatically with GPLv2-only
  components); [Unconfirmed/for legal review for this exact plugin set]. Two safe paths:
  1. Do not ship VLC's GPL plugins: ship only LGPL-compatible plugin DLLs (and `plugins.dat` generated from that
     subset) after checking each plugin's license from this exact VLC build. Expect reduced format coverage if GPL
     codec plugins (x264/FFmpeg GPL build) are removed.
  2. Ship the plugin folder unchanged only together with a matching written source offer / source archive for VLC
     3.0.24 and its included libraries, and confirm AGPL+GPL compatibility with counsel.
- **Current packaging.** `cmake/packaging.cmake` installs `ConquerorVLC.exe` always; the `vlc/` runtime is installed
  only when configured with `SPLORER_VLC_RUNTIME` (CMake copies `vlc/` from the build tree, including `COPYING.txt`
  and `plugins/`). With the default empty `SPLORER_VLC_RUNTIME`, no VLC binaries are redistributed; the helper uses
  the user's installed VLC (as on the development PC, VLC 3.0.24 in `Program Files\VideoLAN\VLC`). If a release
  enables `SPLORER_VLC_RUNTIME`, add the license/source notice decision above and test the shipped `vlc/` folder
  on a machine with no installed VLC.
- `THIRD_PARTIES.md` already lists LibVLC as LGPL-2.1-or-later with plugins mostly LGPL/some GPL, shipped in `vlc/`
  unchanged with its `COPYING.txt` only when built with `SPLORER_VLC_RUNTIME`. The recommendation for Claude is to
  keep the runtime opt-in until the plugin subset/source-offer decision is made, and record the exact VLC version
  and hashes in the installer manifest.

## Unconfirmed

- Whether the 3.0.24 Windows zip contains any SDK headers (the download directory listing has no `sdk` archive;
  Conqueror used headers from the 3.0.24 source tag).
- The exact `vlc-cache-gen.exe` command-line behavior if `plugins.dat` is missing or stale; the helper falls back to
  plugin scanning by LibVLC if `plugins.dat` is absent, but startup may be slower. [INFERENCE]
- Per-plugin license for every DLL in `C:\Program Files\VideoLAN\VLC\plugins` (only codec plugins were inspected).
