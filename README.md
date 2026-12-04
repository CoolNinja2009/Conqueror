# BareSplorer

A Windows 11 file manager written in C11 on the [Bare](../Bare) UI framework. See
[PRODUCT_SPEC.md](PRODUCT_SPEC.md) for what it is meant to become.

It has two appearances, switched from the dock's More menu:

- **Liquid** (the default) is its own design. The window is a sheet of glass over the live desktop. The
  navigation pane runs its full height, under a wordmark. The open folder is named in large type at the
  top of its panel, with the trail of folders above it and the counts beside them. Commands float in a
  glass dock at the panel's foot. Menus spring out of the button that opened them. Glass can be Frosted
  or Clear.
- **Normal** reproduces Windows 11 Explorer's layout, as the spec asks.

Both follow the Windows light/dark theme, accent colour, reduced motion and high contrast settings, or
a theme you pick.

## What works (milestone 1, Navigation)

- **Folders**
  - Real enumeration on a worker thread.
  - The first rows of a big folder appear after 90 ms, then more arrive in batches; small folders appear once, already sorted.
  - Natural order ("file 2" before "file 10"), folders first, sorting by name, date, type or size.
  - Hidden items on request.
  - Live updates when the folder changes, debounced so a burst of writes is one refresh.
  - Each state has its own screen and recovery action: loading, empty, not found, access denied, drive not ready, and no filter matches.
- **Tabs and history**
  - New, close and reopen closed tabs (Ctrl+T, Ctrl+W, Ctrl+Shift+T).
  - Ctrl+Tab and Ctrl+1–9.
  - Back, Forward and Up (Alt+Left, Alt+Right, Alt+Up, Backspace). Up lands on the folder you came from; Back restores the focus and scroll position.
- **Selection**
  - Click, Ctrl and Shift clicks.
  - Arrow keys, Page Up/Down, Home and End with Shift and Ctrl.
  - Space, Ctrl+A and Esc.
  - Type-ahead.
  - Ctrl+Shift+C copies paths.
- **Views:** details with resizable, sortable columns, or thumbnails (pictures and videos are decoded by Windows).
- **Preview pane** (Alt+P): a picture or the big icon, metadata, and the start of text files.
- **Home and This PC:** known folders and drives with capacity bars.
- **Address bar** (Ctrl+L, Alt+D, F4, or a click on the title) works like Explorer's:
  - A folder or file path opens it.
  - `cmd`, `cmd /k …`, `cmd /c …` and `>command` run in the current folder.
  - Programs with arguments are found via App Paths, then PATH (never the browsed folder).
  - Protocols such as `ms-settings:` and `shell:` targets open.
  - A path that doesn't exist never runs. You get Search and Run in Command Prompt instead.
  - A pasted multi-line command asks before it runs.
  - Typing and arrow-key suggestions never run anything.
- **Search box** (Ctrl+F): filters the current folder as you type. The indexed search the spec describes (goz, ripgrep) is milestone 2.

File operations (New, Cut, Copy, Paste, Rename, Share, Delete) are in the dock and command bar, disabled
until milestone 3.

## Build

You need CMake 3.24 or later, and either Visual Studio 2022 (MSVC) or MinGW-w64 GCC with Ninja. Bare is
expected next to this folder; otherwise pass `-DBARE_DIR=<path>`. SDL3 is fetched by Bare's build.

```powershell
cmake -S . -B build-msvc -G "Visual Studio 17 2022" -A x64
cmake --build build-msvc --config Release
build-msvc\bin\Release\BareSplorer.exe [folder or file]
```

```powershell
cmake -S . -B build-gcc -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build-gcc
build-gcc\bin\BareSplorer.exe
```

Both compilers build warning-free at `/W4` and `-Wall -Wextra -Wpedantic -Wshadow`.

### The icon

Save the artwork as `res/icon.png`, then run `python tools/make_icon.py` (needs Pillow) and configure
again. The script cuts the glass tile out of its background and writes `res/BareSplorer.ico` (the .exe,
window and taskbar icon) and `res/brand.png` (drawn beside the wordmark). Without them the build uses a
glyph.

## Tests and measurements

```powershell
ctest --test-dir build-msvc -C Release
```

- **`test_addr`** checks the address bar rules: paths, quoting, `%VARS%`, commands, `>`, programs,
  protocols, UNC folders and suggestions.
- **`test_fs`** checks directory loading: empty and invalid folders, natural order, re-sorting, hidden
  items, identity across renames, change watching, and releasing a listing while it loads.
- Both run in disposable folders under `%TEMP%`.

`tools\make_fixture.ps1` makes a folder of 100,000 files with mixed names, plus empty and nested folders,
for trying large listings. `bench_fs <folder>` times loading one.

Measured on the development PC with a warm cache, 100,000 files on an SSD and a 120 Hz display:

- **Loading:** first rows at 90 ms, everything sorted in 105–119 ms (`bench_fs`).
- **Live frames** (`BARESPLORER_FRAMETIMES=<file>`):
  - The UI pass takes about 1.1 ms typically, at most 1.6 ms while flinging through the list.
  - Selecting all 100,000 items and jumping End and Home stays under 3.4 ms.
  - Frames keep pace with the display. The worst interval after startup was one 24 ms frame while reloading the 100,000 files on Back.
  - File types (name and icon) resolve on a worker, so a slow shell handler never stalls a frame.

These are development numbers, not the spec's reference-PC results.

For checking visuals, Bare's `BARE_CAPTURE`, `BARE_RECORD` and `BARE_EVENTS` (mouse, wheel, keys and
typed text, by frame) work here too. `BARESPLORER_APPEARANCE` picks the look for a run: `liquid` or
`normal`, plus `dark` or `light`.

## Layout

| Path | What |
|---|---|
| `src/fs.c` | Directory listings: worker thread, batches, sort keys, change watching |
| `src/addr.c` | Address bar: classify what was typed, suggest, run or open it |
| `src/util.c` | UTF-16 and UTF-8 conversion, paths, sizes and dates |
| `src/shell.c` | Shell icons and type names, known folders, drives, theme settings, clipboard |
| `src/tabs.c` | Tabs, history, the filtered view, selection |
| `src/look.c` | The two appearances' colours, glass and motion; shared buttons |
| `src/ui_chrome.c` | Tabs, window buttons, tool bar (Normal) and folder header (Liquid), address field |
| `src/ui_side.c` | Navigation pane |
| `src/ui_files.c` | Folder states, details, thumbnails, Home and This PC |
| `src/ui_panels.c` | Main panel, dock and command bar, menus, preview, overlays |

Windows paths stay UTF-16 (wide Win32 APIs) and become UTF-8 only at the Bare UI boundary.

## Licence

AGPL-3.0-or-later; see [LICENSE](LICENSE). Third-party components are listed in
[THIRD_PARTIES.md](THIRD_PARTIES.md).
