# The platform layer (src/plat/)

Milestone 6 puts every Win32, COM and Shell call of Conqueror behind small C interfaces in `src/plat/`.
Windows uses `src/plat/win/`. The milestone 17 preview uses `src/plat/mac/` for a subset of these interfaces.
The Mac browser shares the command definitions and file interface. It has its own tab state and UI.
The full Windows application still uses wide paths in many modules. See README.md for the current limits.
Linux has all of the interface. `src/plat/posix/` has the code that macOS can also use, `src/plat/linux/` has the code for
the kernel and the desktop of Linux, and `src/plat/sdl/` has the window, the clipboard and drag and drop.

## The rules

1. Code outside `src/plat/` must not include `<windows.h>` or another Windows SDK header. `tools/check_plat.cmake`
   checks this in each build (the `check_plat` target).
2. Code outside `src/plat/` compiles with "implicit function declaration" as an error (MSVC C4013, GCC
   `-Werror=implicit-function-declaration`). Thus a call to a Windows function without its header also fails.
3. Do not use Windows types outside `src/plat/`: `DWORD`, `HANDLE`, `HWND`, `BOOL`, `LONG`, `FILETIME`, `MAX_PATH`,
   `INVALID_HANDLE_VALUE`, `HRESULT`. Use `uint32_t`, the opaque `Plat*` types, `bool`, `PlatAtomic`, file times as
   `uint64_t`, `PLAT_PATH_MAX`, `NULL` and `PlatResult`.
4. Paths stay `wchar_t` (UTF-16) on Windows below the UI. A `PlatChar` is `wchar_t` on Windows and `char` (UTF-8)
   on other systems, so the interface also permits UTF-8 paths.
5. A function of the layer that fails returns `NULL` or `false` and sets the last error (`plat_last_error()`).
   The `PLAT_ERR_*` values are the Win32 error codes on Windows, so stored codes and messages do not change.

6. `wchar_t` has 32 bits on Linux. Use `plat_utf8_to_utf16` and `plat_utf16_to_utf8` for the text of the UI: they give wide
   text on each system. Do not write a file or a pipe message from a `wchar_t` array.
7. A separator is `PLAT_SEP` (wide), `PLAT_SEPC` (narrow) or `PLAT_SEPW` (in a literal). `check_plat` counts the lines with a
   fixed backslash in each file. When a new line is no path (JSON, a command line), change the number in its list.
8. In a wide print call, use `%ls` for a wide string and `%hs` for a narrow one. `check_plat` stops `%s`.
9. A file name of Linux can have bytes that are not UTF-8. They become U+DC80 to U+DCFF in the program and the same bytes on
   the disk again. Use `name_for_view` (`src/util.c`) to show a name.
10. A word that is different on each system ("Recycle Bin", "Trash") comes from `src/words.h`.

## The headers

| Header | What it has |
| --- | --- |
| `plat_base.h` | `PlatChar`, `PL("...")`, the `PLAT_ERR_*` codes, `plat_last_error`, `plat_error_text`, `PlatResult`, `plat_random`, `plat_guid_text`, `plat_secure_zero` |
| `plat_sync.h` | `PlatLock` (reader-writer), `PlatCond`, `PlatEvent`, `plat_wait_any`, `PlatThread`, COM apartments (`plat_thread_os_begin`), atomic operations |
| `plat_time.h` | ticks, the performance counter, file times, `PlatDate`, local date and time text |
| `plat_text.h` | UTF-8 and UTF-16 conversion, case-insensitive comparison, case change, sort keys |
| `plat_file.h` | attributes (`PLAT_ATTR_*`), `PlatFile` (open, read, write, rename, identity), folder listing (`PlatDir`), volumes |
| `plat_proc.h` | processes (`PlatProc`, kill on close), pipes, libraries, the environment, command line arguments, the registry |
| `plat.h` | all of the above |

Each subsystem has its own header next to these, and its Windows file in `src/plat/win/`. CMake takes each
`src/plat/win/*.c` into the `conqueror_plat` library.

| Header | What it has |
| --- | --- |
| `plat_paths.h` | known folders (`plat_known_folder`: Desktop, Downloads, the local app data folder and others) |
| `plat_fsinfo.h` | file identity by handle in the 64-bit and 128-bit forms, reparse tags, folder reads with file ids |
| `plat_watch.h` | the folder watcher: a signal for each change, or the changed items one by one |
| `plat_fileop.h` | copy, move and delete through the system's file operation engine (with the Recycle Bin), and the items that it made |
| `plat_clip.h` | the clipboard: file lists, cut or copy, text, images, virtual files (`PlatClipData`), the hand-off to a second window |
| `plat_dnd.h` | drag and drop: the drop target, the dropped files and their effect (`PlatDragData` is a `PlatClipData`) |
| `plat_shell.h` | icons and type names, shortcut targets, the file pickers, "is this a program", the animation setting |
| `plat_shell_menu.h` | the Windows context menu ("Show more options"), its verbs, Share and Properties |
| `plat_launch.h` | open a file, a folder or a link with its app, and start a helper process |
| `plat_media.h` | the duration of a media file from the system's property store |
| `plat_player_ipc.h`, `plat_player_window.h` | the pipe between Conqueror and the player processes, and the player's window |
| `plat_pipe_client.h` | the client side of a local service's pipe (used by `src/goz.c`) |
| `plat_worker.h` | worker processes with a private pipe and a job object (the archive worker) |
| `plat_font.h` | installed fonts: the file of a font, a font for a character, the icon font (Linux) |
| `plat_apps.h` | Linux only: the applications for a type, the default application, owner and permissions |
| `plat_ui.h` | the UI thread's COM apartment, the owner window for menus and dialogs, mouse and menu key state, display names |

## The test

`tests/test_plat.c` uses only the interface: it includes no Windows header. Its fixtures are under the temporary
folder: Unicode names, long paths (more than 400 characters, `\\?\`), hard links, junctions, a folder that
denies reading, a missing path, the watcher, threads, a process with a pipe, the environment, dates and icons. It
does not test the clipboard, the Recycle Bin, shell actions or drag and drop, because these change the user's
session. The `check_plat` test runs the header check under ctest.

On Linux, `tests/posix/win.h` gives the fixtures of the tests the Win32 calls that they use, and
`tests/posix/test_linux.c` tests the parts that Windows does not have.

## How to move a subsystem

1. Find the Windows calls in the file (`grep` for `windows.h` and the CamelCase calls).
2. Use a function of the base headers when one fits. Otherwise, add a function to the subsystem's header in
   `src/plat/`. Give it the meaning that the caller needs ("watch this folder"), not the shape of the Win32 call.
3. Put the Windows code in `src/plat/win/<subsystem>.c`. Move the code as it is, so that the behaviour does not
   change.
4. Remove the Windows headers from the file, build, and run ctest.

Programs that are only a Windows window around a library (the VLC helper) and adapters that must include a
library's Windows headers (the 7-Zip adapter) are in `src/plat/win/` as a whole.
