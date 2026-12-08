# Handoff log

Newest entry first. After each task, add an entry so the next agent can carry on without asking.

```
## YYYY-MM-DD, <agent>, <task name>
- Changed: files touched and what changed
- Checked: build and tests run, and their result
- Open: what is left, what is broken, anything claude should review
```

---

## 2026-12-08, claude, BareSplorer Player: anti-aliased controls over the video
- Changed: the window region (all or nothing per pixel, so jagged edges) is gone. `src/play/play.c` now has three
  windows: Bare's SDL window at the bottom takes all input; the video window (mpv) and a "face" window sit over it,
  both layered, mouse-transparent, no-activate tool windows owned by it, kept to its client rect. The face shows
  Bare's frames through the new Bare call `bare_window_frames` (premultiplied BGRA) with `UpdateLayeredWindow`.
  Bare redraws on every wake, so mpv's time and cache are read once per frame (`read_clock`) instead of observed,
  and the UI wakes at 4 Hz while the controls show (2 Hz in PiP). PiP keeps the SDL window topmost (SDL resets it
  to not-topmost as it moves its window). `ui.c` takes clicks, the wheel and double-clicks in Bare again;
  `opts_rect` and the region code are removed.
- Checked: MSVC and GCC builds; all 11 test suites pass, the player test with the real 61 s video. Scripted checks
  on the player's own windows: hit-testing reaches Bare's window through the two above it; the windows follow
  moves, minimise, restore and maximise (client rect, not the maximised frame); PiP is topmost on all three and
  Esc restores; F and a double-click go fullscreen. An on-screen capture shows smooth corners and translucent panels.
- Open: a hand check of the edges and of dragging and resizing with a real mouse. Esc doesn't leave fullscreen
  with this machine's mpv config, because a user script (online_cover) forces an ESC binding; mpv.exe does the same.

## 2026-12-08, claude, BareSplorer Player (libmpv), tile scrubbing, the get-a-player sheet
- Changed: `src/play/` builds `BareSplorerPlayer.exe`: `mpvlib.c` loads libmpv-2.dll at run time (API 2.x,
  `third_party/mpv/client.h`); `play.c` the two windows, mpv's command line, keys forwarded to mpv as keypresses;
  `ui.c` the controls; `thumbs.c` frames from a hidden second mpv (now `thumbs_at(fraction)`, and an empty path lets
  go of the file); `opts.c` every mpv option, command and binding. The see-through overlay didn't work (Windows
  ignores alpha on a D3D12 flip swapchain, and owning the controls window from the video window left it
  invisible), so the controls window is unowned and cut by `SetWindowRgn` to the rects the controls drew last
  frame; the video window (a tool window with a resize frame and no border) takes the rest of the mouse, drags and
  edge resizes, and each window follows the other. mpv's child window is disabled so the mouse reaches ours.
  `player.c` finds BareSplorerPlayer.exe (with its libmpv) first, then also winget's Links folder. `ui_files.c`
  scrubs video tiles; `ui_getplayer.c` is the sheet when no player is found (`ui_ops_play`). CMake: the player
  target, libmpv copied from `SPLORER_LIBMPV_DIR`, BareSplorer links mpvlib.c and thumbs.c. Packaging: the player
  staged in `player/`, the wizard's BareSplorer Player section (on by default), mpv's GPL, Copyright and
  `SOURCE.txt` in `licenses/mpv`. `tools/test_installer.ps1` checks the player files. Bare is unchanged: a DWM
  blur-behind branch for `.transparent` windows was tried and dropped, since it doesn't work with D3D12.
- Checked: MSVC and GCC builds clean apart from the earlier warnings. All test suites pass; `test_player` with
  `BARESPLORER_TEST_VIDEO` (61 s mkv) runs the real-player test against BareSplorerPlayer.exe: length 61000, end
  watched, 24.7 s after a kill at about 24 s, 13.2 s after closing its window at about 13.5 s (63 checks, 0
  failed). On-screen captures of the player's own windows (only when unobscured): video with the controls over it,
  the context menu, picture in picture. A Bare capture of the get-a-player sheet. The Release installer (36.4 MB)
  passes `tools/test_installer.ps1` (21 checks).
- Open: see the follow-ups in TASKS.md (hand checks with a real mouse, the unticked installer option, a real winget
  install).

## 2026-12-08, claude, VLC helper and choosing the player
- Changed: new `src/vlc_helper.c` builds `BareSplorerVLC.exe` (its own target, no splorer_core). It loads libvlc.dll
  at run time (prototypes, the event struct and event numbers are copied from LibVLC 3.0.24's headers; it refuses a
  version that isn't 3.x). It plays in its own window with a GDI control strip, an overlay strip in fullscreen, track
  menus, and keys. It creates the pipe given by `--input-ipc-server` (first instance, one instance, no remote
  clients) and writes mpv-style events: path, file-loaded, duration, pause, time-pos (at most 4 a second),
  playback-restart once the clock reaches `--start` and after each seek, end-file eof/error/quit, and shutdown.
  `player.c`: `player_find_vlc` (helper beside the exe, LibVLC from `vlc\` beside it, `BARESPLORER_VLC_DIR`, or
  VideoLAN's InstallDir), `PlayerKind`, the `player` setting (`player_preferred`/`player_set_preferred`), the
  cached `player_available`, `player_play(path, start, kind)` (the other player if the chosen one is missing;
  `PLAYER_NO_MPV` became `PLAYER_MISSING`), watch sessions saved as `"mpv"` or `"vlc"`, and `player_close` for tests.
  UI: palette "Play videos in mpv/VLC", the context menu's "Play in VLC/mpv" when both are installed, and new
  toasts. CMake: `SPLORER_VLC_RUNTIME` copies a VLC 3 folder to `bin/vlc` and runs vlc-cache-gen; packaging
  installs the helper and that folder.
- Checked: MSVC and GCC builds are clean (apart from the earlier warnings in look.c, ui_panels.c, ui_transfer.c and
  backdrop_win32.c). ctest passes 11/11. `test_player` with `BARESPLORER_TEST_VIDEO` set to the fixture's 61 s
  mkv: mpv and VLC both give a length of 61000, mark the end watched, keep 24.4-24.8 s after a kill at about 24 s,
  and 13.1-13.3 s after closing the window at about 13 s. The helper's pipe events were read directly (Space gives
  pause true; closing sends time-pos, end-file quit and shutdown). Window captures, taken with PrintWindow: playing,
  seeked and paused, the track status, fullscreen, and a Cyrillic and emoji file name. A Bare capture shows "Play in
  VLC" in the context menu, and clicking it started the helper and saved `last_player = 'vlc'`.
- Open: the gemini `docs/notes/libvlc.md` note isn't written; the helper was built from the 3.0.24 headers
  (VideoLAN's GitHub mirror, since the 3.0.24 win64 zip has no `sdk` folder). The overlay strip in fullscreen
  wasn't checked by eye. VLC 3.0.24 was installed from winget for testing.

## 2026-12-08, claude, mpv adapter
- Changed: new `src/player.c/.h` (splorer_core, links bcrypt): finds mpv (setting `player.mpv`, `BARESPLORER_MPV`, beside
  the exe, PATH), starts it with `--input-ipc-server=\\.\pipe\baresplorer-mpv-<128 random bits>`,
  `--resume-playback=no`, `--start` and `--force-window=immediate`, and follows it on its own thread: checks the pipe's
  server process is that mpv, observes path, time-pos, duration, pause and eof-reached, and checkpoints watch history
  every 5 s while playing, on pause, after a seek's playback-restart, on end-file (eof: watched), on a path change, on
  shutdown or a broken pipe. Nothing is saved before the first playback-restart of a file. `ui_files.c`: Play /
  Resume / Start over pills on a hovered or focused video tile (the tile's own click is now handled after them).
  `ui_context.c`, `ui_palette.c`, `ui_ops.c` (`ui_ops_play`, `ui_ops_play_target`, `ui_ops_can_resume`), `main.c`
  (`player_quit` before `watch_free`). New `tests/test_player.c` with a fake mpv pipe server.
- Checked: MSVC and GCC build; ctest 11/11 on both (`test_player` 30 checks: pause, seek, end, crash, 0:00 before
  the start seek, playlist with a \u-escaped name, nested replies, private playback, quit, finding mpv). A recording
  in %TEMP%\bs-media shows the pills on hover and the missing-mpv toast on a real click.
- Open: when this was written, mpv hadn't been found yet. Since then, App Paths finds it and `real_mpv` drives
  a real mpv (see the VLC helper entry). Written without `docs/notes/mpv.md`
  (gemini's note is still to do): review the event handling against it. The 5 s timer isn't tested (it would need a
  5 s wait). No UI to choose mpv's path. Continue watching and sort by last watched are next.

## 2026-12-08, claude, posters and durations (milestone 4)
- Changed in Bare (committed there, only these hunks): `BarePictureOptions` gets `.poster` (the system's thumbnail
  providers make the picture and Windows caches it; the file is decoded only when they have none) and
  `.cached_only` (only a thumbnail Windows already keeps, the file is never opened). `bare__media_thumb` takes
  `cached_only`. Waiting picture jobs not drawn in the last frame that drew pictures are dropped at the start of a
  frame (`forget_unwanted` in `src/picture.c`), so scrolled-away rows don't use the workers.
- Changed here: new `src/media.c/.h` (in splorer_core): video lengths from System.Media.Duration on one reader
  thread, at most 64 queued and newest first, dropped when not asked for since the last frame (`media_frame` in
  main.c). Online-only files use GPS_FASTPROPERTIESONLY. A read over 10 s is given up on and a new reader carries
  on (after 4 hung readers it stops for the run). Migration 7 `media_cache`, pruned to 20,000 rows on load, and
  matched by size and mtime. `ui_files.c`: video tiles use `.poster`, online-only files use `.cached_only`; a length
  chip at the bottom right; the bar uses the property length when watch history has none; on a picture the bar's
  track is dark. `ui_history.c`: Clear thumbnails (the saved lengths). New `tests/test_media.c` (WAV fixtures).
- Checked: MSVC and GCC build (GCC's only warnings are the old ones in `ui_transfer.c` and `backdrop_win32.c`);
  ctest passes 10/10 with both. In %TEMP%s-media (ffmpeg-made 5 s, 12 s, 61 s, 5:30 and 1:02:05 videos in mp4,
  mkv and webm, a Cyrillic name, a 0-byte mp4, random bytes as mkv): recordings in Liquid dark and Normal light
  show posters and lengths for each real video and icons for the broken two. A seeded 24-minute position with no
  length shows a 39% bar in Details and on the tile.
- Open: the ffmpeg fallback still waits for `docs/notes/thumbnails.md`. No real online-only file was tested (none
  that's safe to use here). Decoding is still in-process (the spec asks for worker processes with timeouts). Details
  has no Length column (saved views store 4 widths). The WAV property handler rounds down to whole seconds, so the
  tests use whole-second files. `build-gcc` had FETCHCONTENT_FULLY_DISCONNECTED and no SQLite: I reconfigured it
  with FETCHCONTENT_SOURCE_DIR_SQLITE pointing at build-msvc's copy. An emoji in a file name draws as a box
  (font fallback).

## 2026-12-05, claude, glass backdrop going stale (fixed in Bare)
- Changed: `Bare/src/backend/backdrop_win32.c` (committed in Bare): at rest the backdrop worker now watches other
  processes' window events (SetWinEventHook, out of context, on its thread). A window below BareSplorer in the
  z-order that moves, shows, hides, closes, is renamed or redraws under it causes one fresh look (hidden from
  capture for 120 ms), then it settles. Windows on top (screenshot overlays, menus) are ignored.
- Checked: a test window behind BareSplorer changing colour every 2 s: the glass followed each change with
  BareSplorer untouched, and BareSplorer stayed in screenshots. CPU at rest 0.19 s per 5 s with changes behind, 0
  with none.
- Open: a desktop that changes with no window event (video wallpaper, a video playing in a window behind) still
  updates only on the next event or move.

## 2026-12-05, claude, watch history
- Changed: new `src/watch.c/.h` (in splorer_core) and migration 6 `watch_history` in `db.c`: rows in memory
  with ID and path maps, identity by volume serial plus file ID (`file_id` is INTEGER, not the BLOB in
  schema.md), path plus size/mtime fingerprint as the fallback, sessions with `session_seq`, Mark watched, Clear
  progress, Clear all, private playback (`playback.private`). `tabs.c`: `tab_watch_key` from the listing, no disk
  access. `ui_files.c`: bars on video rows and tiles. `ui_context.c`, `ui_palette.c`, `ui_ops.c`: Mark watched
  and Clear progress. `ui_history.c`: Clear playback history. New `tests/test_watch.c`.
- Checked: build clean, ctest 9/9. In %TEMP%s-watch with seeded rows: bars in details and thumbnails,
  "12 minutes in" for an unknown length, the Watched chip, Mark watched and Clear progress from the menu, Clear
  playback history with its count and confirmation.
- Open: the players (mpv adapter) call watch_begin/watch_checkpoint; Continue watching and sort by last
  watched come with them. No setting for private playback in the UI yet.

## 2026-12-05, claude, goz adapter
- Changed: new `src/goz.c/.h`: a client for goz's pipe `\\.\pipe\goz-v1` (checks the pipe's owner is SYSTEM or
  Administrators, Hello, JSON queries, binary result pages, WTF-8 paths, cancel by closing the pipe, a pool of one
  connection). `query.c`: `query_goz_text` turns the positive name terms into goz syntax. `fs.c`:
  `fs_search_indexed` asks goz (first 100 rows, then the rest), keeps rows under the root that pass the whole
  query and the hidden rule, and falls back to the walk. `tabs.c` uses it for folder searches; the status line
  says "from the index". New `tests/test_goz.c` with a fake server.
- Checked: build clean, ctest 8/8. goz isn't installed on this PC yet, so the real service is untested; the user
  has the downloaded v0.7.2 and runs `gozd.exe install` elevated themselves.
- Open: Ctrl+Shift+F (Home) still walks; once goz is installed, search a %TEMP% fixture and compare with the walk.

## 2026-12-05, claude, keyboard-only use
- Changed: new `src/ui_nav.c`: items in the sidebar, the Home and This PC pages and the Sort/View/More menus
  register each frame (`ui_nav_item`); the next frame's arrows go to the nearest item that way, Home/End,
  Enter/Space activate, Shift+F10 or the Menu key open its context menu at the item (`ui_ctx_place`). Scroll
  columns keep the current item in view (`ui_nav_reveal`). `main.c`: F6/Shift+F6 cycle sidebar, pane, second
  pane (`cycle_focus`); an open menu takes the arrows; with a Tab-focused button Enter/Space press only it and an
  arrow returns the keys to the files. `ui_files.c`: Shift+F10/Menu key open the menu at the focused row, or the
  folder's menu with nothing selected. The pane focus press check moved to `ui_mouse_went_down`. Share is
  disabled when the selection has a folder.
- Checked: build, ctest 7/7. In %TEMP%s-font: F6 into the sidebar, arrows, Home/Enter; F6 into Home's cards
  (starts top left, scrolls with the keys, clears the dock); Shift+F10 at a row and with nothing selected; Tab to
  Refresh and Enter (no folder opened), Down back to the list; arrows in the Sort menu.
- Open: the Menu key couldn't be sent by the test tool, so it's untested (same path as Shift+F10).

## 2026-12-05, claude, Share
- Changed: `shell_menu.c`: `shell_share` finds the `Windows.ModernShare` verb in the items' shell menu and runs it,
  with a small site (IOleWindow plus IServiceProvider) set on the menu, since the handler asks its site for the
  window and fails with ERROR_INVALID_WINDOW_HANDLE without one. `shell_can_share` checks the ModernSharing handler
  is registered. `ui_ops.c`: `ui_ops_can_share`, `ui_ops_share`. Share in the Normal command bar, the Liquid dock,
  the context menu and the palette ("Share the selection").
- Checked: build, ctest 7/7; in %TEMP%s-font the sheet opens for a file from the palette and the command bar
  (closed without sharing).
- Open: nothing.

## 2026-12-05, claude, Inter instead of Segoe UI
- Changed: the user asked to drop the Explorer font. `main.c` loads no Segoe UI or Bahnschrift; the UI, headings
  and names use Bare's built-in Inter. `app.h` wraps `bare_text` and `bare_input` so every string goes through
  `ui_text_font` (`look.c`): text with characters outside Inter's subset uses Segoe UI (Cyrillic, Greek, Arabic...),
  Microsoft YaHei (CJK, kana) or Malgun Gothic (Hangul), loaded on first need. PRODUCT_SPEC still says Segoe UI
  for Normal; the user's request overrides it.
- Checked: build, ctest 7/7; %TEMP%s-font with Latin, accented, Cyrillic, Greek, Chinese, Japanese and Korean
  names in Liquid and Normal, and Home.
- Open: Bare's Inter is a Latin-1 subset, so Cyrillic and Greek names fall back to Segoe UI. Shipping Inter's full
  faces with the app would draw those in Inter too.

## 2026-12-05, claude, split view
- Changed: `App` gains `split`, `pane2` (a Tab outside the strip) and `pane`; `active_tab()` returns the focused
  pane, so the address bar, keys and commands follow focus (`main.c`: `app_split`, `ui_focus_pane`,
  `app_other_pane`, `app_tab_by_uid`, F6, Ctrl+W closes the second pane). `ui_panels.c` draws the two panes with a
  title row each; a press anywhere in a pane focuses it (GetAsyncKeyState edge plus hover, and row presses in
  `ui_files.c`, since a child row takes the column's own press). `ui_files.c` salts element IDs by pane (`PID`,
  `PIDI`). `ui_transfer.c`: "Copy/Move to the other pane" sheet, then the same `transfer_into` as paste. Palette:
  Split view, Other pane (F6), Copy and Move to the other pane.
- Checked: build, ctest 7/7. In %TEMP%s-split, in Liquid and Normal: open from the palette, navigate the second
  pane, focus by click, copy to the other pane with the sheet and Undo toast, drag a file from one pane into the
  other (moved), F6, Ctrl+W and the close button.
- Open: the second pane isn't saved across restarts. chatgpt's m3-wording task covers the pane sheet's wording.

## 2026-12-05, claude, bulk rename
- Changed: new `src/rename.c`/`.h` in `splorer_core`: `rename_plan` (a new name with # numbers, find and replace,
  case; refuses invalid, duplicate and taken names, where a name held by another item that's being renamed away
  isn't taken) and `rename_apply` (straight renames first, items whose name another batch item has now through a
  `~bsrn-<pid>-<i>.tmp` name, and back to the old name if the final step fails). New `src/ui_rename.c`: the sheet
  with the live before/after preview; F2 with more than one selected opens it (`ui_ops.c`). `ui_transfer.c`:
  `UNDO_RENAMES` renames a batch back through `rename_apply`. The test cases freebuff should write are listed at
  the top of `rename.h`.
- Checked: Release build, ctest 7/7. A scratch program (not committed) against `rename.c` passed a swap, a chain,
  numbering, find/replace with and without match case, taken, duplicate, invalid, Title case, a case-only rename,
  and a swap with one file locked (error 32 reported, the other rolled back, no temporary name left). In the app,
  in `%TEMP%s-ren`: six files to "Trip ###" (one was already "Trip 002", a chain) and Undo, in Liquid; find
  "img_" replace "Photo " with Enter, in Normal.
- Open: plans are O(n^2) for duplicates and taken names, fine for hundreds, slow for many thousands. The rename
  runs on the UI thread. While testing I launched the app once without `BARESPLORER_STATE_DIR` by mistake; it
  opened on the real Downloads and I cancelled a Rename sheet before anything changed (`twitch.zip` is intact).

## 2026-12-05, claude, drag and drop, and tasks for milestones 2 to 4
- Changed: new `src/ui_dnd.c`. It replaces SDL's drop target on the window with an OLE one that reads CF_HDROP,
  finds the folder under the pointer among zones the UI registers each frame (folder rows and tiles, the list's
  own folder when not searching, pinned folders and drives), picks Explorer's effect (same drive moves, another
  copies, Ctrl/Shift), labels the drag image through IDropTargetHelper and DROPDESCRIPTION, and does the drop next
  frame through `ui_xfer_drop`. A move is reported back as an optimized move (performed NONE, logical MOVE), so the
  source never deletes. Our own drags are drawn by Bare inside the window; past the edge they go to SHDoDragDrop
  with the shell's data object. `ui_transfer.c`: paste and drop share `transfer_into` (any destination folder).
  `ui_files.c`/`ui_side.c`: zones, the drop highlight, drag start. `tabs.c`: one more frame after a view rebuild,
  because Bare hit-tests against last frame's layout and a press right after a refresh landed on the row that was
  there before (found while testing: a drag picked up the wrong item). TASKS.md: work for all agents for
  milestones 3 and 4.
- Checked: Release build, ctest 7/7. In `%TEMP%s-dnd`: dragged a file and folders onto folder rows, onto a pinned
  fixture folder in the sidebar, a folder onto itself ("Can't go inside itself"), a drag started right after a drop,
  Ctrl+Z after a drop, in Liquid and Normal; the disk matched each time.
- Open: not tested with the test tool (it can't drag over Explorer): a drop from Explorer or the desktop, and a drag
  out of the window to Explorer and back. The first press on an inactive window doesn't start a drag. No autoscroll
  near the list's edges, no spring-loaded folders, no drops on tabs or the breadcrumb. Bare's one-frame-old hit
  test is worth fixing in Bare itself.

## 2026-12-05, claude, S5 clear history controls, and typed-path casing
- Changed: new `src/history.c` (migration 5, `history`: kind, norm, value, used_at, uses; newest 100 per kind)
  records folders entered (`enter()` in `tabs.c`), searches (Enter or leaving the box with text) and commands
  run from the address bar (`commit` and Run in Command Prompt in `ui_chrome.c`). Recent folders and earlier
  commands are added to the address suggestions ("Recent", "Run before"; a command only fills the field), and
  recent searches show under the empty search box. New `src/ui_history.c`: the Clear history sheet (More menu
  and Ctrl+K) with one Clear per list (recent locations, searches, closed tabs, commands), each confirmed with
  ChatGPT's wording and followed by its toast, plus "Remember commands I run" (`history.commands`).
  Separately, `path_disk_case` in `util.c`: a typed path in other capitals opens with the disk's names.
- Checked: Debug and Release build, ctest 7/7 (test_addr has the casing cases). Scripted runs in TEMP
  fixtures: history written and read back after a restart, the suggestions and search menu, each Clear
  confirmed, Cancel keeps the list, Ctrl+Shift+T does nothing after clearing closed tabs, the toggle saved;
  state.db read with sqlite3 after each. Sheet checked in Liquid and Normal.
- Open: playback history and thumbnails aren't kept yet, so the sheet doesn't list them. history.c is in the
  app target only, so it has no unit test; a core split would let freebuff test it.

## 2026-12-05, freebuff, Installer smoke test script
- Changed: new `tools/test_installer.ps1` only, plus the task's checkbox. It takes the setup exe as `-Setup`,
  refuses to run while `HKCU\Software\Microsoft\Windows\CurrentVersion\Uninstall\BareSplorer` exists, then
  installs silently to `%TEMP%\BareSplorer-setup-test\app` with `/S /D=...` (one argument string, since NSIS
  wants `/D` last and unquoted). It checks the setup's exit code; `BareSplorer.exe`, `LICENSE.txt`,
  `licenses\Bare.txt` and `Uninstall BareSplorer.exe`; the HKCU Uninstall key's DisplayName, DisplayVersion,
  InstallLocation and QuietUninstallString; and the Start menu shortcut in the current user's Programs folder.
  It then runs the uninstaller with `/S`, waits up to 30 s (the NSIS uninstaller copies itself to `%TEMP%` and
  returns before it finishes) and checks the files, the install folder, both HKCU keys and the shortcut are
  gone. Prints `N checks, M failed` and exits 1 if anything failed. A leftover test folder from an earlier run
  is removed first; it is never a real install, since the key check refuses those.
- Checked: ran it against the existing `build-msvc\BareSplorer-0.1.0-setup.exe`: 18 checks, 0 failed, exit 0
  (install, files, key, shortcut, then silent uninstall and everything gone). Also checked the refusal: with an
  empty `...\Uninstall\BareSplorer` key created temporarily, the script stopped with the "already installed"
  message before changing anything, and the key was deleted afterwards. No build or ctest run: this task has
  no C changes.
- Open: it does not check optional files (`vcruntime140.dll` can be absent when CMake warns, and `rg.exe` only
  ships with `-Rg`), and it does not open the installed app. NSIS was not installed locally, so the run used
  the setup exe already in `build-msvc` rather than a fresh one.

## 2026-12-05, claude, S4 saved folder views
- Changed: new `src/views.c` with migration 4 (`saved_views`, keyed by scope and the lower-cased normalised
  path). All views are read into memory at start. Entering a folder (`enter()` in `tabs.c`) applies the folder's
  own view, else the closest subtree view above it, else the all-folders view, else keeps the tab's look.
  Saving or "Use inherited view" updates every open tab and writes one row in the background. The View menu
  gets a section whose heading says where the current view comes from ("Saved for Nested and its
  subfolders"), with This folder, This folder and subfolders, All folders and Use inherited view. Ctrl+K has
  the same four. Column widths moved from `App` to each `Tab` (`ui_files.c`), and `app.col_w` is what new
  tabs start with (and the saved setting). A new tab copies the current one only when nothing is saved for
  its folder.
- Checked: Release build, ctest 7/7. In a `%TEMP%` fixture and state folder, recorded saving all folders (date),
  Nested and subfolders (thumbnails), and Deeper itself (details by size). Deeper inherited thumbnails before
  its own save, and the root used the all-folders view. After a restart, Deeper typed as `...\NESTED\DEEPER\`
  got its own view, and the View menu showed "Saved for this folder" with This folder ticked. Use inherited
  view brought back Nested's thumbnails, a restart kept it, and the folder row was gone from the database.
- Open: group by and density don't exist in the app yet; the table has columns for them. Found, not
  fixed: a path typed in another case shows in that case in the title and breadcrumb ("DEEPER") instead of
  the name on disk. That's the address bar, from before S4.

## 2026-12-05, claude, S3 session restore and closed tabs
- Changed: new `src/session.c` with migration 3 (`session_tabs`, `session_visits`). It writes the open and closed
  tabs with their full history when they change (at most every 2 s, `bare_wake_in` so an idle window still
  writes) and on exit, and restores them at start when `restore_session` is on (default on). A command-line
  folder opens as one more tab. `tabs.c` gained `TabState`, `tab_capture` and `tab_restore`, and closed tabs
  keep their whole history now (`main.c`). Saved scroll is applied only once the tab is on screen, since a
  background tab's list isn't laid out. The preference is in the More menu ("Start-up") and Ctrl+K. A
  forced-look run neither restores nor saves tabs.
- Reviewed: freebuff's "More database tests" are kept unchanged.
- Checked: Release build, ctest 7/7. In a `%TEMP%` fixture and state folder: built history in two tabs and
  closed a third, and `session_*` held each visit with focus and scroll. A restart brought both tabs back, the
  same one active, Deeper focused and scrolled to file 30, with Back and Ctrl+Shift+T working. With Deeper
  renamed away, its tab opened on "This folder doesn't exist" and the other tab normally. Turning restore off
  from Ctrl+K saved `restore_session = 0`, and the next start opened only the command-line folder.
- Open: one window only. Window size, position and split view wait for split panes and multiple windows.

## 2026-12-05, freebuff, More database tests
- Changed: `tests/test_db.c` only, plus the task's checkbox. Added seven cases, each with its own state
  folder (except the last, which must not be a folder):
  - `a_thousand_posted_jobs`: 1,000 `db_post` jobs each run `CREATE TABLE IF NOT EXISTS scratch (n
    INTEGER)` and insert one row; after `db_close`, a reopen counts 1,000 rows, all distinct, 0 to 999.
  - `a_thousand_setting_keys`: 1,000 different keys set, then all 1,000 read back after a reopen.
  - `a_call_sees_everything_queued_before_it`: five posted rows then `db_call` counts 5, then one more and
    a second call counts 6.
  - `four_threads_set_their_own_keys`: four threads each call `db_set_int` 250 times on their own key;
    the last value is right in memory and after a reopen.
  - `non_latin_state_folder`: a state folder named with Cyrillic, CJK and an emoji (surrogate pair) opens
    `DB_OK`, `db_problem()` is empty, and a Cyrillic setting survives a reopen.
  - `empty_file_opens_fresh`: a 0-byte `state.db` opens `DB_OK`, gets the current schema, and a setting
    written to it survives a reopen.
  - `state_folder_that_is_a_file`: `BARESPLORER_STATE_DIR` naming a plain file gives `DB_NOT_SAVED` and a
    non-empty `db_problem()`, while the in-memory database still answers this run.
  Fixtures stay under `%TEMP%` through `fx_begin`/`fx_dir`/`fx_file`; the real `%LOCALAPPDATA%` is never
  used. No `// FAILS:` cases were needed and `src/db.c` was not changed.
- Checked: `test_db.exe` builds and reports 2,098 checks, 0 failed. ctest 7/7 (addr, fs, search, roots,
  ops, transfer, db all passed). The full `cmake --build build-msvc --config Release` does not finish: it
  fails in `src/main.c` (lines 54, 69 and 404) on a `TabState`/`Visit` type mismatch and a missing
  `TabState.path`. That is claude's uncommitted S3 session work (`src/session.c` is untracked and
  `src/app.h`, `src/tabs.c`, `src/main.c`, `src/db.c` are modified), not this task's files; the `test_db`
  target itself built cleanly and all test targets built.
- Open: the state-folder-that-is-a-file case cannot use `use_state_dir`, because that helper creates the
  folder first; it sets `BARESPLORER_STATE_DIR` directly to a file made with `fx_file`. claude should
  review `src/main.c`/`src/app.h` so the app target builds again before the next full build.

## 2026-12-05, claude, Review of freebuff's name and rename tests
- Reviewed: freebuff's `tests/test_ops.c` change is kept as it is, apart from removing the `// FAILS:` markers.
- Fixed: `ops_check_name` now also refuses `COM¹`-`COM³` and `LPT¹`-`LPT³` (U+00B9, U+00B2, U+00B3), which
  Windows reserves (`src/ops.c`).
- Checked: Release build, ctest 7/7.

## 2026-12-05, claude, S2 settings and pins
- Changed: `main.c` loads the user's choices at start (`settings_load`) and writes only what changed each frame
  (`settings_save`): appearance, theme, glass, hidden items, preview and navigation panes, column widths. With
  `BARESPLORER_APPEARANCE` set nothing is saved. New `src/pins.c` keeps the sidebar's pins in `favorites`
  (migration 2 in `db.c`). They are the known folders until the first change, then the stored list, which is
  read without touching the folders. Pin and Unpin are in the item, place and empty-space menus, and Move up
  and Move down on a pin in the sidebar (`ui_context.c`, `ui_side.c`). Toasts use chatgpt's wording.
- Checked: Release build, ctest 6/7. The failing suite is `ops`, freebuff's 3 intended `// FAILS:` cases. In a
  `%TEMP%` fixture and state folder, recordings did: pin Folder A and B, unpin Desktop from the sidebar,
  Alt+P, then a restart showed all of it. Then Move down, a column drag and Ctrl+K "Normal", and the next
  start was Normal with the preview open. `state.db` held exactly those rows, migration 2 upgraded the older
  file, and a run with `BARESPLORER_APPEARANCE=liquid-light` left the settings untouched.
- Open: reordering is by menu only. Dragging pins in the sidebar can come with drag and drop. Pinned searches
  (`kind = 'search'`) wait for the search work.

## 2026-12-05, freebuff, Name and rename edge cases
- Changed: `tests/test_ops.c` only. `is_dir` and `there` now go through `path_for_api`, so a full path whose
  255-character name makes it too long for a plain Win32 call works. New cases: `COM0` and `LPT0` are not
  reserved (like `COM10`), `CON.tar.gz` is, and the superscript forms `COM¹`, `COM²` and `LPT³.tar.gz` are. A
  255-character name made into a folder and renamed; an emoji name (U+1F600 surrogate pair) made into a folder,
  renamed and renamed back; a folder renamed to a name differing only in case, and a folder renamed to a name a
  folder already has; `ops_free_name` gives "New folder (6)" while "New folder" through "New folder (5)" exist.
  Marked the task `[x]` in `TASKS.md`.
- Checked: `cmake --build build-msvc --config Release` passed. ctest 6/7; the `ops` test reports 93 checks,
  3 failed, all three the superscript cases (left in with `// FAILS:` as the task asks). Every other new case
  passes, including the 255-character folder and the emoji round trip.
- Open: `src/ops.c`'s reserved check only accepts ASCII `1`-`9`, so Windows-reserved `COM¹`/`COM²`/`LPT³` slip
  through. Claude can widen it to the superscript digits if the app should refuse them.

## 2026-12-05, claude, S1 database core
- Changed: SQLite 3.54.1 is fetched by CMake (`CMakeLists.txt`, pinned to sqlite.org's SHA3-256) and built as a
  `sqlite3` static library. New `src/db.c`/`src/db.h` in `splorer_core`: per-user `state.db` (or
  `BARESPLORER_STATE_DIR`), WAL (a rollback journal on network folders), `quick_check` at open, migrations in
  one transaction, one writer thread with batched jobs and a savepoint per job, settings cached in memory.
  A damaged file is set aside, and a read-only or newer file is read into memory and not written. `main.c` opens
  it at start, shows `db_problem()` once as a toast, and closes it on exit. New `tests/test_db.c` (6 cases).
  THIRD_PARTIES.md and README.md updated.
- Reviewed: chatgpt's `docs/notes/state-wording.md`, saved from the user's paste and ticked, with the
  damaged-settings text used in `db.c`. gemini's `docs/notes/sqlite.md` agrees with S1, and its network-folder
  point is now handled. Its two open questions are settled: CMake 3.24+ accepts `SHA3_256`, and sqlite3.c builds
  at `/W0`.
- Checked: Release build, ctest 7/7 (test_db 49 checks). The app launched on a `%TEMP%` state folder, created
  `state.db`, and exited with code 0, with the WAL checkpointed away.
- Note: `build-msvc` has `FETCHCONTENT_FULLY_DISCONNECTED=ON`. It was turned off for one configure to fetch
  SQLite and then turned back on. A fresh build folder fetches it normally.
- Open: nothing calls `db_set_*` yet. S2 wires settings and pins. freebuff's "More database tests" is ready.

## 2026-12-05, gemini, Transfer engine research note
- Changed: created `docs/notes/transfer-engine.md` and marked the task `[x]` in `TASKS.md`. Documented with Microsoft Learn citations and Windows SDK `10.0.26100.0` header constants/signatures: `IFileOperation` & `IFileOperationProgressSink` callbacks (lifecycle, per-item `Pre*`/`Post*`, recursive child notifications, `hr*` + `psiNewlyCreated` + `GetAnyOperationsAborted`), collision flags (`FOF_RENAMEONCOLLISION`, `FOFX_PRESERVEFILEEXTENSIONS`, `FOFX_KEEPNEWERFILE`, `FOF_NOCONFIRMATION`) and prompting without Shell dialogs via preflight + split batches or `CopyFile2`, sink/dialog cancellation, cross-volume moves (`FOFX_MOVEACLSACROSSVOLUMES`, partial-failure folder merges), long-path caveats (`MAX_PATH`, `\\?\`, `LongPathsEnabled` + `longPathAware`), `FOFX_ADDUNDORECORD` vs app-managed undo limits, `CopyFile2` + `CopyFile2ProgressRoutine` trade-offs, and OLE drag/drop + clipboard (`CF_HDROP`, `CFSTR_SHELLIDLIST`, `CFSTR_PREFERREDDROPEFFECT`, `CFSTR_PERFORMEDDROPEFFECT`, `CFSTR_PASTESUCCEEDED`, `CFSTR_FILEDESCRIPTORW`/`CFSTR_FILECONTENTS`, `OleSetClipboard`/`OleFlushClipboard`, Delete-on-Paste & optimized vs unoptimized moves), with unconfirmed behaviors called out explicitly.
- Checked: doc-only task; verified exact symbols/constants against Windows SDK `10.0.26100.0` headers and Microsoft Learn docs. No code or build changes made.
- Open: `claude` can review `docs/notes/transfer-engine.md` alongside the transfer/clipboard/drag-drop work.

## 2026-12-05, gemini, SQLite on Windows research note
- Changed: created `docs/notes/sqlite.md` and marked the task `[x]` in `TASKS.md`. Documented from sqlite.org (with direct page citations): stable release (`3.54.1`), amalgamation ZIP (`https://sqlite.org/2026/sqlite-amalgamation-3540100.zip`, `2,990,966` bytes) and SHA3-256 (`92281c86e2957f9b9305890f9ac04204caa7b677cc868dc326d942689df28e30`) + CSV product data verification, recommended embedded compile-time options (noting `SQLITE_THREADSAFE=0` must not be used for writer+reader connections), threading modes (`0`/`2`/`1` and per-connection mutex overrides), UTF-8 path requirements for `sqlite3_open_v2` (`sqlite3_open16` vs UTF-8), WAL behavior on network/redirected folders and `locking_mode=EXCLUSIVE`, `PRAGMA integrity_check` ($O(N \log N)$) vs `PRAGMA quick_check` ($O(N)$), and corruption detection/recovery (`.recover`, `sqlite3recover.c`, keeping `state.db` together with `-wal`/`-shm`/`-journal`).
- Checked: doc-only task; verified directly against sqlite.org documentation pages; no code or build files touched.
- Open: marked unconfirmed/runtime-only items in `docs/notes/sqlite.md` (live Windows Offline Files / OneDrive KFM interaction with WAL `-shm`, exact `sqlite3recover.c` source inclusion vs CLI `.recover`, and `SQLITE_THREADSAFE=2` vs `1` choice if background checkpoint/state workers ever share a handle) for `claude` when integrating SQLite.

## 2026-12-05, claude, Saved state planning
- Changed: `TASKS.md` only. Added "Saved state (SQLite), next up": claude S1 to S5 (database core, settings and
  pins, session restore, saved folder views, clear controls), a SQLite research note for gemini, wording and a
  manual test for chatgpt, and `tests/test_db.c` for freebuff once S1 is in.
- Checked: nothing to build, documents only.
- Open: S1 waits on one decision from the user: fetch the SQLite amalgamation in CMake (pinned URL and hash),
  or commit it under `third_party/`. freebuff's task waits for S1's `db.h`.

## 2026-12-04, claude, Sidebar fix, drive search, right-click menus, palette, Liquid redesign
- Fixed: the sidebar's pinned folders often ignored clicks. Closed menus stayed in the layout, invisible, at the
  top left, and their rows caught the clicks. Closed menus and the toast now leave once faded (`ui_panels.c`).
- Search: Home's search (Ctrl+Shift+F) walks the known folders and then every ready local, removable and cloud
  drive. The roots take turns, 64 folders each. A root inside another root is walked once, and the Windows
  folder is skipped unless hidden items are on (`fs_search_roots_except`, `fs.c`; test in `test_roots.c`).
- Added: right-click menus (`ui_context.c`) and the shell's own menu with Properties and Open with
  (`shell_menu.c`), the Ctrl+K palette (`ui_palette.c`), the Home dashboard (`ui_home.c`), and recent files
  (`shell_recent.c`).
- Design: Bahnschrift display face, flat content cards, the accent rail for "here" and the selection,
  radii by role, colour tokens (`warn`, `hue[]`) in `look.c`. Window buttons are amber, green and red.
- Bare: added `rdown`/`rup` (right button) to `BARE_EVENTS` in `../Bare/src/bare.c`, not committed there.
- Checked: build and ctest 6/6. Recordings in a `%TEMP%` fixture: sidebar clicks, the item and empty-space
  menus, the palette, Home in dark and light, and Normal.
- Not checked: the shell's own menu ("Show more options") and Properties windows, because the recordings
  can't drive a modal Windows menu. Needs a manual try.
- Open: pin and unpin, and saving settings (accent choice, a customisable Home), wait for persistence.
  Drag and drop is not built yet.

## 2026-12-04, freebuff, Query edge-case tests
- Changed: `tests/test_search.c` only. Added `query_edge_cases` (run after `words_phrases_and_exclusions`)
  covering Cyrillic case folding and CJK order, a 255-character name with text and wildcard queries, empty
  quotes `""` (parses as an empty query), a lone `-` as plain text, `ext:` with spaces (`ext: jpg` is a
  syntax error; spaces inside the quoted value are dropped), and `size:` decimals (`1.5mb`, `>1.5mb`,
  `1.25kb`). Marked the task `[x]` in `TASKS.md`.
- Checked: `cmake --build build-msvc --config Release` passed. `test_search.exe` reports 109 checks, 0 failed
  (content checks skipped without rg). ctest passes 6/6. No `// FAILS:` entries were needed; `src/query.c`
  was not changed.
- Open: nothing for this task. Without `BARESPLORER_RG` the ripgrep checks still skip.

## 2026-12-04, chatgpt, Manual test script for the first file operations
- Changed: added `docs/notes/file-ops-manual-test.md` with numbered expected results for New folder, Rename, Recycle Bin and permanent Delete in fresh fixtures for Normal and Liquid; marked the task `[x]` in `TASKS.md`.
- Checked: compared the script with README's File operations section and `tools/make_fixture.ps1`. Documentation only; no app, build or tests run.
- Open: a tester still needs to run the script, including the locked/read-only cases and the shell warning on a dedicated no-Bin or size-limited test drive.

## 2026-12-04, claude, New folder, Rename, Delete
- Changed: new `src/ops.c`/`ops.h` (name checks, free names, New folder, Rename that never replaces, Delete
  through IFileOperation on a worker: Recycle Bin with the shell's own too-big warning, or permanent) and
  `src/ui_ops.c` (the sheets, toasts, selecting the new or renamed item). Keys F2, Delete, Shift+Delete,
  Ctrl+Shift+N; command bar and dock buttons enabled. Shortcuts are off while a sheet is open. The selection
  drops items that are gone once the listing is complete (`update_sel_stats`). New `tests/test_ops.c`.
- Checked: MSVC and GCC builds clean; ctest 5/5 (ops: 67 checks, permanent delete only, in %TEMP%). Captures
  of every sheet in Normal and Liquid, driven with real keys and clicks in a fixture: New folder (made and
  selected, name taken), Rename (extension question, renamed and selected, CON refused), permanent delete of
  three (Enter doesn't confirm, the click does), and one move to the Recycle Bin, checked in the Bin.
- Open: Undo, the transfer engine, bulk rename. The Recycle Bin size warning wasn't triggered (needs a drive
  without a Bin). The permanent-delete button uses the accent colour, not a danger colour.

## 2026-12-04, claude, search everywhere, examples, Back
- Changed: `fs_search_roots` in `src/fs.c` (the walker split into `walk_root`, run once per root; results carry
  their folder's full path; a root that can't be read is skipped). Home's search box and Ctrl+Shift+F search
  the known folders (`tab_lists`, `search_everywhere` in `src/tabs.c`); `tab_entry_path` takes full folders.
  A menu of query examples under the empty search box (`ui_search_menu` in `src/ui_chrome.c`). Back restores
  the search text, mode and order (`save_visit`/`load_visit`). New `tests/test_roots.c` (added to the test
  list in `CMakeLists.txt`). README updated.
- Checked: MSVC build clean; ctest 4/4 (roots: 16 checks). Captures in Normal and Liquid of the menu, Home
  searching and Home with no matches; a recording of clicking `ext:pdf` in the menu (the box keeps focus and
  typing carries on); Back from a result's folder brings "deep" back with the result selected. Fixture in
  %TEMP%. Home's results were not captured with real names, since they'd list personal folders.
- Open: the goz adapter; content search over several folders (rg takes one root today).
- Reviewed: freebuff's `-Variety` fixture diff, gemini's `goz.md`, chatgpt's `file-ops-wording.md`. Kept.

## 2026-12-04, chatgpt, File operation wording
- Changed: created `docs/notes/file-ops-wording.md` with exact dialog, validation, error, transfer, Undo, and toast text; marked the task `[x]` in `TASKS.md`.
- Checked: compared the wording with `docs/notes/file-ops-checklist.md` and the File management section of `PRODUCT_SPEC.md`. Documentation only; no build or tests run.
- Open: claude should review the strings when implementing file operations and offer Undo only for verified reversible outcomes.

## 2026-12-04, gemini, goz research note
- Changed: created `docs/notes/goz.md` from `https://github.com/mustafaahci/goz` (`v0.7.2`) and marked the task `[x]` in `TASKS.md`. Documented with file and line citations: `\\.\pipe\goz-v1` DACL + owner-SID trust check, all `Request`/`Response` messages (`Hello`/`features`, `QueryRequest`, binary `Results` layout with `iflags`, `Status`, `GetConfig`/`SetConfig`, `Watch`/`Watching`/`Changed`), paging (`PAGE_ROWS=4096` / 8 MiB `more` streaming vs `offset`/`limit` re-queries) and lack of relevance ranking in `goz`, pipe-close cancellation (including the non-pipelining rule for `relay_pages`) and `generation` semantics (`0` in `QueryResults`, monotonic per-volume in `Status`/`Changed`), `volumes_incomplete`/`metadata_pending`, journal loss/remount/drive-letter behavior (including stale `VolumeState.mounts` if a drive letter changes while a volume stays online), `gozd install` setup, and standard-user capabilities.
- Checked: doc-only task; inspected `v0.7.2` source (`goz-core`, `goz-daemon`, `goz-winfs`, `goz-cli`) and `docs/*.md` without installing or running `goz`. No repo code or build files touched.
- Open: `claude` now has both `docs/notes/goz.md` and `docs/notes/ripgrep.md` to proceed with the `goz` adapter (`src/search.c`), `ripgrep` content search, and `Ctrl+Shift+F` tasks.

## 2026-12-04, freebuff, Fixture variety
- Changed: `tools/make_fixture.ps1` only. Added an optional `-Variety` switch that creates a `Variety`
  folder inside `<Path>` with Cyrillic, CJK and emoji names (built from code points so the script stays
  ASCII for Windows PowerShell 5.1), a hard link, a read-only file and a 40-level nested chain with a
  file at the bottom. Marked the task `[x]` in `TASKS.md`.
- Checked: ran it twice in a fresh `%TEMP%` folder with `-Count 20 -Variety`; both runs finished with no
  errors, the 40-level file exists, the link reports `HardLink`, the read-only file is `ReadOnly`, the
  names round-trip as U+041F.., U+65E5.., U+6771.. and surrogate pairs D83D DE00 / D83C DF89, and nothing
  was written outside the target. `cmake --build build-msvc --config Release` passed and ctest passed 3/3
  (addr, fs, search). First attempt failed because the local
  `$variety` variable collided with the case-insensitive `-Variety` switch; renamed to `$vdir`.
- Open: nothing for this task. README still describes only the base fixture; the task did not name it.

## 2026-12-04, claude, installer wizard
- Changed: `cmake/packaging.cmake` (install rules for an "app" component only, so Bare's and SDL's install
  rules stay out; `vcruntime140.dll`; license notices; optional bundled rg via `SPLORER_RG_EXE`; CPack
  settings), `cmake/NSIS.template.in` (the per-user wizard and uninstaller), `tools/make_installer.ps1`,
  `tools/make_installer_art.py`, and an include at the end of `CMakeLists.txt`. Docs: README, THIRD_PARTIES.
- Checked: `tools\make_installer.ps1` makes a 1.9 MB setup exe. In a disposable folder: a silent install
  copies the files, registers in Installed apps and adds the Start menu shortcut only; the installed app
  starts; an update while it's open is refused (exit 2), and works once it's closed; uninstall removes
  everything it installed and keeps a file put in the folder, and removes the folder when it's empty.
  Captured the Welcome, License, Options and Folder pages from the real wizard.
- Open: not tested on a clean machine or a Windows N edition. Not signed. Files dropped in a later version
  aren't removed on update. NSIS's File needs backslash paths (see the note in packaging.cmake).

## 2026-12-04, claude, content search with ripgrep
- Changed: `fs_content_search` and `fs_find_rg` in `src/fs.c`. A metadata-only walk first lists what to skip
  (online-only files, junctions, hidden items) in a temporary ignore file. rg then runs with `--json` in a
  kill-on-close job, and each file becomes a result with its first matching line. The search box got a
  Contents toggle (`src/ui_chrome.c`), `src/tabs.c` runs content searches, and result rows have a second line
  with the match marked (`src/ui_files.c`); the summary and no-match texts changed to match. Content tests are
  in `tests/test_search.c`.
- Checked: MSVC and GCC build without warnings; ctest passes 3/3, and `test_search` passes 112 checks with
  `BARESPLORER_RG` set (89, with the content checks skipped, without it). Recordings in Normal and Liquid of a
  real toggle click, the results, the Down key, a regex error and no matches. No rg or ignore files are left
  behind after cancelled searches.
- Open: rg.exe isn't shipped (tested with a local copy through `BARESPLORER_RG`). Online-only files are
  always skipped. freebuff: the content tests sit at the end of `tests/test_search.c`, so add query cases above
  them.

## 2026-12-04, gemini, Check the search test plan against what shipped
- Changed: added a "Coverage against current search (no index yet)" section to `docs/notes/search-test-plan.md` and marked the task `[x]` in `TASKS.md`. Mapped which functional checks and 100-query groups can run now against `fs_search` + `query.c`, which wait for `goz`, `ripgrep`, or remaining Milestone 2 UI work (`Ctrl+Shift+F`, examples menu, Back persistence), and noted exact shipped syntax caveats (`ext:`, `date:month`, no `{n}` or `(...)` groups in `query.c`, `FS_SEARCH_MAX` = 250,000).
- Checked: cross-checked `docs/notes/search-test-plan.md` against `README.md`, `src/query.h`, `src/query.c`, `src/fs.h`, `src/fs.c`, `src/tabs.c`, and `tests/test_search.c`; no code or build changes made.
- Open: `goz` research note (`docs/notes/goz.md`) still awaits the `goz` source location from the user.

## 2026-12-04, claude, search core (milestone 2, without an index)
- Changed: added `src/query.c`/`.h` (query syntax, filters, wildcards, a small regex engine, ranking);
  `fs_search` in `src/fs.c` (a breadth-first walk published like a folder listing, with relevance and Folder
  sorts); search state in `src/tabs.c`. In the UI, a Folder column, the search states and scope, and keys in
  the search box. Also `tests/test_search.c` and a search mode in `bench_fs`.
- Checked: MSVC and GCC build without warnings; ctest passes 3/3. Recordings of a real search, the no-match
  state, a syntax error, Esc, Enter, Down + Ctrl+Enter, and Normal appearance. A search of the 100,000-file
  fixture finishes in 128–182 ms warm.
- Open: goz adapter, ripgrep content search, Ctrl+Shift+F and the examples menu are still to do (see
  TASKS.md). Reviewed freebuff's address bar tests: kept as they are.

## 2026-12-04, freebuff, Address bar edge-case tests
- Changed: `tests/test_addr.c` only. Added an `A&B` folder with `report&final.txt`, plus tests for ampersands in names (`..\A&B\report&final.txt`), quoted paths with padding, trailing spaces, tabs and CRLF, an unmatched quote, `cmd /c` with `&` (both `/c` and `/k`), and a UNC folder (`\\server\share\my dir & more`) with spaces and ampersands. The extra root folder changed `folder_suggestions` from 5 to 6 folders. Marked the task `[x]` in `TASKS.md`.
- Checked: `cmake --build build-msvc --config Release` passed; `ctest --test-dir build-msvc -C Release` passed 3/3 (addr, fs, search). `test_addr` reports 97 checks, 0 failed. An earlier build failed to link while claude's `src/fs.c`/`src/query.c` work was in progress; it passed once that landed.
- Open: nothing for this task; no `// FAILS:` entries were needed. Note that classifying a raw nonexistent UNC path would call `GetFileAttributesW` over the network, so the UNC case goes through `addr_build` as the existing test does.

## 2026-12-04, chatgpt, File operation checklist
- Changed: created `docs/notes/file-ops-checklist.md` and marked the task `[x]` in `TASKS.md`. Covered selection identity, Shell operations, conflicts, cancellation, full disk, locked files, disconnected shares, partial outcomes, undo and context actions.
- Checked: cross-checked against the “File management” and “Context actions for the current selection” sections of `PRODUCT_SPEC.md`; documentation only, so no build or tests run.
- Open: claude should review the checklist against the eventual transfer and context-menu implementation.

## 2026-12-04, chatgpt, Search test plan
- Changed: created `docs/notes/search-test-plan.md` and marked the task `[x]` in `TASKS.md`. Included a controlled fixture, correctness and recovery cases, permission checks, and 100 representative query intents with warm latency measurement.
- Checked: cross-checked against the “Search” and “Performance and release acceptance” sections of `PRODUCT_SPEC.md`; documentation only, so no build or tests run.
- Open: record the shipped query syntax and pinned backend versions when the search integration is implemented.

## 2026-12-04, gemini, SQLite schema draft
- Changed: created `docs/notes/schema.md` and marked the task `[x]` in `TASKS.md`. Drafted tables for `schema_migrations`, `settings`, `windows`/`tabs`/`tab_history`/`closed_tabs`, `favorites`, `saved_views` (with `folder`/`subtree`/`global` scopes and lookup precedence), `transfer_jobs`/`transfer_items`, and `watch_history` (with volume/file ID + path/fingerprint identity and `session_seq` guard).
- Checked: doc-only task; no code or build changes made. Cross-checked against `PRODUCT_SPEC.md` and `src/app.h`.
- Open: draft only for `claude` to review and finalize.

## 2026-12-04, gemini, ripgrep integration note
- Changed: created `docs/notes/ripgrep.md` and marked the task `[x]` in `TASKS.md`. Documented `rg.exe` invocation (`--no-config`, `--json`, `-e`, `--`), Win32 Job Object / `TerminateProcess` cancellation, `--encoding` and `--json` `"text"` vs Base64 `"bytes"` handling, folder-tree scoping (`--max-depth`, `--one-file-system`, `--hidden`, `--no-ignore`, `-g`), and a captured `rg --json` sample line.
- Checked: verified flags and captured sample `rg --json` output against local `ripgrep 15.2.0` (`+pcre2`) on Windows; no code or build changes made.
- Open: `goz` research note (`docs/notes/goz.md`) is still pending the user providing the `goz` location; `claude` can proceed with `src/search.c` design once `goz.md` is done.

## 2026-12-04, claude, set up coordination
- Changed: added TASKS.md, HANDOFF.md, CLAUDE.md and GEMINI.md (both point to AGENTS.md).
- Checked: nothing to build.
- Open: freebuff, gemini and chatgpt each have tasks in TASKS.md.
