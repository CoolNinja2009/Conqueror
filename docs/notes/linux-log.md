# Linux port: the log

The plan is `docs/plans/m21-linux-port.md`. This file has the state of the work, each decision, the gates, the gaps and
the points for the owner. A session that continues the work reads this file first.

## State

- Last finished step: all of `src/plat/` has a Linux part, and `Conqueror` links in the VM (phase 2, not yet all tests).
- Next step: the headless tests on Linux, then the first window (phase 3).

## Work folders

| Folder | Branch | Use |
|---|---|---|
| `Conqueror-linux` | `linux-port`, from `m15-18` at `d6d3e64` | The code |
| `Bare-linux` | `linux`, from `main` at `0c22c74` | The framework |
| `Conqueror-linux/build-win` | not in Git | The Windows build of this branch |
| VM `~/build-conqueror` | copies of the two folders | The Linux build. `~/src` is the owner's folder: do not change it |

## Decisions

1. `master` does not have the macOS commits, so the base is `m15-18`, as the plan says.
2. `PLAT_SEP` (wide character), `PLAT_SEPC` (narrow character), `PLAT_SEPW` and `PLAT_SEPS` (literals) and `PLAT_ROOT_LEN`
   are in `plat_base.h`. `plat_is_sep` accepts `/` and `\` on Windows and only `/` on Linux, because `\` is a normal
   character of a Linux file name.
3. Paths and names compare with `plat_path_cmp`, `plat_path_ncmp` and `plat_path_equal`: the case is ignored on Windows and
   counts on Linux. Path keys in the database use `plat_path_fold`. Extensions, search text and sort order ignore the case
   on both systems.
4. A drive is a root path and not a letter. `plat_drive_roots` gives all roots, and `plat_drive_root` gives the root of a
   path with no disk access. `Drive.root` holds a full path, because a Linux mount point can be long.
5. The code for the `\\?\` prefix, for the registry and for pipe names stays in the shared files. It has no effect on Linux.
6. The Microsoft C functions come from `src/plat/plat_compat.h`, which the build includes before each file. The wide printf
   is Conqueror's own code. glibc refuses a wide text with U+DC80 to U+DCFF, and musl has other rules for `%s`.
7. A search in the history ignores the case on Linux too. Only the locations keep it.
8. The platform layer has three Linux folders. `posix/` has the code that macOS can use too. `linux/` has the code for Linux.
   `sdl/` has the code that needs the window (clipboard, drops, window place). The headless tests do not link `sdl/`.
9. A lock is a futex word, an event is an eventfd, and a named event is a FIFO in the runtime folder. Each object that a
   thread can wait for has one file descriptor, so `poll` waits for all of them.
10. The id of a file is its inode mixed with its birth time. The id of a volume comes from its UUID. A path from an id
    is not possible, so `plat_path_from_id` reports "not supported".
11. An item is hidden when its name starts with a dot. A file is read-only when nobody has the write permission. A
    symbolic link is a link item. "Create shortcut" makes a symbolic link.
12. A copy goes to a temporary name in the target folder, and a rename puts it in place. The copy keeps the mode, the times,
    the ACL and the extended attributes.
13. The trash follows the freedesktop rules: the home trash, `.Trash/<uid>` and `.Trash-<uid>` on other volumes.
14. Pipes between the processes are Unix sockets in the runtime folder (mode 0600), and the server checks the user.
15. Child processes that must end with Conqueror get `PR_SET_PDEATHSIG` from one permanent thread.
16. A folder watch uses inotify. When the kernel has no free watches, and for network folders, a timer reads the folder.
17. Caches are in `$XDG_CACHE_HOME/conqueror`, and all other state is in `$XDG_STATE_HOME/conqueror`.
18. libcurl, libmpv, libX11 and D-Bus are loaded at run time. mbedTLS (signatures) and SDL3 are built in.
19. The pictures of file types are Conqueror's own, from a small painter. The names of the types come from
    shared-mime-info.
20. Metadata: ffprobe and ffmpeg for songs and videos, own code for the EXIF data of a JPEG. Other pictures are read-only.
21. Quick look plays sound with libmpv.
22. The setting for the default file manager is the line for `inode/directory` in `mimeapps.list`. The earlier line is saved.
23. Global hotkeys work on X11. Wayland does not let a program take keys, so the call reports "not supported" there.
24. The tests use the same files on both systems. `tests/posix/win.h` has the Win32 calls that the fixtures need, and
    `tools/linux/test_source.py` changes the backslash in test paths. A test of a Windows part stays in `#ifdef _WIN32`.
25. A Linux name can have all characters but `/`. The names "." and "..", a name of only spaces and a name of more than
    255 bytes are refused. `PLAT_NAME_BAD` has the characters that the system refuses.
26. The address bar opens a terminal for "terminal", "cmd" or the name of a shell. `>text` runs the text in a terminal with
    `$SHELL`. A program that is not a desktop application also runs in a terminal, which stays open. `~` and `$NAME` are
    parts of a path.
27. tmpfs is a fixed local drive. A move between two watched folders is a removed item and a new item.
28. Conqueror refuses to delete or move `/`, the home folder and each mount point.
29. `PLAT_EXE`, `PLAT_PATH_LIST` and `PLAT_PATH_MAX` in `plat_base.h` have the program ending, the separator of `PATH` and the
    usual length of a path (1024 on Linux).
30. Clean groups "by drive" with the mounted volume of the item.
31. `ConquerorAdmin` on Linux copies, moves, deletes and renames only. The trash of root is not the trash of the user, so
    the UI must not offer "as administrator" for the trash and for Clean.
32. `plat_remove_dir` on a link to a folder removes the link. A path with a missing folder gives "path not found".
33. A download has the zone "internet" when it has the attribute `user.xdg.origin.url`.
34. A lock is `flock`: a writer without write sharing takes an exclusive lock, a reader takes a shared lock. Other programs
    do not see it, and it never stops a delete or a move.
35. The tests can mark lines that the path converter must not change ("test-text: off" and "test-text: on").

## Gates

### Phase 1, on Windows (22 December 2026)

- Build: no error and no new warning.
- `ctest -j 8`: 62 of 65 tests passed at the first run. `vis`, `quick` and `gitedit` failed under full load. Each passed
  alone (`gitedit` needs 53 seconds). `vis` passed 4 of 4 times on this branch and on `m15-18`: its pause test has a time
  race.

### Phase 2, on Windows (22 December 2026)

- Build: no error. `ctest` in three parts: 65 of 65 tests passed.

### Phase 2, in the VM (22 December 2026)

- All programs build except `ConquerorPlayer`: its window functions come in phase 7.
- `ctest`: 57 of 58 tests passed. `clean_run` is skipped after 75 correct checks, because `ravager` is not built yet.
- Windows after the same changes: 65 of 65 tests passed.
- The timers of the VM wake up to 0.5 seconds late (measured with a small program that only sleeps). So a test with a short
  limit can fail there. `rules` failed for this reason in 1 of 48 runs. `engine_folder_settle` now waits longer.
- Faults that the tests found, now corrected: characters above U+FFFF in the editor, a missing end mark in the text
  conversion, a crash in `plat_file_attr_tag`, the search index for `/`, and an empty hidden folder that an export left
  when it could not write to the target folder.

### Phase 0, in the VM

- Bare builds, and 23 of 23 Bare tests passed. The capture under Xvfb waits for the end of the package setup.

## Gaps

- `plat_path_from_id`: Linux has no call for this. The editor follows a renamed file by the names in the folder watch.
- Preview handlers, the shell menu, previous versions, cloud marks: Linux has no such service.
- TIFF pictures: Conqueror reads their size, but it does not show them.
- Metadata of PNG, TIFF and WebP pictures cannot be changed.

## For the owner

None yet.
