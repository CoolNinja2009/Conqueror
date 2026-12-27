# Milestone 5 release pass

This note records the release pass of 16 December 2026: the parity captures of the two appearances, the
measurements against the performance table in PRODUCT_SPEC.md, and the items that only the owner can do.

## Test computer

| Item | Value |
| --- | --- |
| Processor | AMD Ryzen 7 7700X, 8 cores |
| Memory | 31 GB |
| Graphics | NVIDIA GeForce RTX 5070 |
| Display | 2560 × 1440, 200 Hz, 100% scale |
| Disk | Kingston SNV3S1000G, NVMe SSD (C:) |
| System | Windows 11 Pro 10.0.26300 |
| Power mode | High performance |
| Build | Release, Visual Studio 2022 x64 |
| Dependencies | SDL 3.4.20, DiligentCore 2.5.6, SQLite 3.54.1, ripgrep 16.0.0, 7-Zip 26.06, stb 6b5799b |

The spec names a reference computer with 16 GB of memory. This computer has more memory and a faster processor,
so the results are best-case values. Measure again on the reference computer before a public release.

## Parity captures

The sweep captured eight screens in four looks (Normal light, Normal dark, Liquid light, Liquid dark) at 100%,
150% and 200%. Each capture used the same folder, the same selection, a 1200 × 700 window and a new state folder.
The screens were: a folder with a selection, the context menu, Settings, a search, the command palette, an
archive, Home and the Compress sheet.

The sweep found these problems. All are fixed:

1. The text in input fields used Bare's 16 px default size, so it was larger than the labels next to it. The
   field text now uses the Conqueror font and size, and the selection in a field is the accent colour.
2. The Liquid sidebar header did not align with the list below it. The tile and the name now align with the nav
   icons and labels. The name is "CONQUEROR" in Bahnschrift capitals on a plate. Inter is the fallback font.
3. In Liquid, a drive row was cut at the bottom of the sidebar, directly on the Settings row. A hairline now
   shows above Settings while the list continues below it.

These differences are intentional:

- Normal dark shows the selected row in grey, as File Explorer does in dark mode. Normal light uses the accent.
- At 150% and 200% the layout is the same as at 100%, because the window keeps the same logical size.

## Measurements

Each frame run used the Release build on the real clock, with scripted input (`BARE_EVENTS`) and the frame log
(`CONQUEROR_FRAMETIMES`). "Build" is the time of the UI pass. "Interval" is the time between frame starts,
presentation included.

| Scenario | Target | Result | Status |
| --- | --- | --- | --- |
| Folder of 100,000 files, first rows (warm) | Under 200 ms | 90 ms first rows, 105 ms sorted (5 warm runs) | Pass |
| Search of 100,000 names below a folder, no index | (no target) | 45 ms with 10,000 matches, 42–48 ms with none | Recorded |
| Scroll the 100,000-file list, Normal light | p95 ≤ 16.7 ms | interval p95 5.3 ms, build p95 0.81 ms | Pass |
| Scroll the 100,000-file list, Liquid dark | p95 ≤ 16.7 ms | interval p95 6.2 ms, build p95 0.61 ms | Pass |
| Scroll 3,000 pictures as thumbnails, Normal light | p95 ≤ 16.7 ms | interval p95 5.9 ms, build p95 0.27 ms | Pass |
| Scroll 3,000 pictures as thumbnails, Liquid dark | p95 ≤ 16.7 ms | interval p95 6.2 ms, build p95 0.24 ms | Pass |
| Warm start to the first frame on the screen | About 300 ms | 242–272 ms, median 250 ms (10 runs) | Pass |
| No redraw after the window settles, Normal | None | No frames after the scroll bar fades | Pass |
| No redraw after the window settles, Liquid | None | 1 frame each 2 s, to update the backdrop | Intentional |
| Search of one million names in the goz index | p95 under 50 ms | Not measured: goz is not installed here | Owner |
| Media recovery in two seconds | 2 s | Not measured: needs the players and a real mouse | Owner |

Notes:

- The start was 301–339 ms in the first measurement. Three changes made it shorter:
  1. `bare_prepare()` starts the GPU device on a thread at the top of `main`.
  2. The setup that needs no window (shell, places, saved state, archive and media setup) runs before
     `bare_window_with`, while the driver makes the device.
  3. The icons of the pinned folders are looked up during that setup. Before, `SHGetFileInfoW` took about 5 ms
     for each one in the first frame. The first frame now takes about 15 ms to build, not 42 ms.
- The floor is now the D3D12 device, about 165 ms in the driver. The frame log has a "# mark" line for each start
  phase, so you can see where the time goes.
- The scroll runs sent 300 wheel steps of 120 units, one each two frames, and measured frames 100 to 700.
- The thumbnail run switched to thumbnails with the command palette, so the thumbnail workers were active
  while the list scrolled.
- The Liquid backdrop update each 2 seconds is the "Screenshots work" setting. "Live" and "Opaque" do not
  have it.

## How to measure again

1. Make the fixtures in %TEMP%: run `tools\make_fixture.ps1 -Count 100000 -Path %TEMP%\conq-perf`, and put a few
   thousand JPEG pictures in a second folder.
2. Run `bench_fs <folder> 6` for the listing, and `bench_fs <parent> 6 <query>` for a search.
3. Start `Conqueror.exe <folder>` with `CONQUEROR_FRAMETIMES=<log>`, `CONQUEROR_APPEARANCE` and a new
   `CONQUEROR_STATE_DIR`. Give `BARE_EVENTS` the wheel steps, for example `100:wheel:120; 102:wheel:120`.
4. Read the "# start" line of the log for the start time, and take the percentiles of the two columns.
5. For captures at other scales, set `CONQUEROR_ZOOM` (for example 1.5) and `CONQUEROR_WINDOW` (for example
   1200x700).

## Items for the owner

These items need a person, other hardware or a change to this computer:

1. Do the clean-computer run in docs/notes/m5-manual-test.md.
2. Decide what the get-a-player sheet's mpv button installs (the task list), then do a real winget install from it.
   (Done on 2026-12-17: the real-mouse Player checks, the setup with the Player option unticked, and
   `tools/test_installer.ps1`.)
3. Measure media recovery in both players.
4. Install goz (now the setup's *Fast search service (goz)* option), and measure the one-million-name search with
   at least 100 queries.
5. Check Narrator and a real contrast theme. (The FastPass automated checks pass on 15 screens, 2026-12-17: see
   docs/notes/accessibility.md.)
6. Try the installer option "Open archives with Conqueror" on a test computer, because it changes the Open with
   lists.
7. Review the LGPL and unRAR licence terms before a public release.
8. Measure again on the 16 GB reference computer.
