# Linux port: the log

The plan is `docs/plans/m21-linux-port.md`. This file has the state of the work, each decision, the gates, the gaps and
the points for the owner. A session that continues the work reads this file first.

## Report (23 December 2026)

All phases (0 to 10) are done. The branch `linux-port` has the code, and the branch `linux` of Bare has the framework. Nothing is
merged or pushed.

**What works.** A test or a capture in the VM showed each of these. The details are in "Gates".

- The window in X11 and in Wayland, all appearances, scale 1, 1.5 and 2, keyboard only, and the look of the desktop.
- Files: list, live refresh, copy, move, rename, trash, Undo, clipboard and drags with other programs, unusual names. A killed copy
  loses no file.
- Search, folder sizes, Tree, archives (with links and permissions), document previews, Quick look, the editor, the Git timeline, the
  terminal, tags, workspaces, rules, plugins and Clean.
- Conqueror Player, the visualiser and the video editor.
- SFTP, FTP, WebDAV and S3 against real servers, the keyring, downloads.
- The setting for the default file manager, and "Show in folder" of other programs.
- The tree for screen readers.

**Tests.**

| Test | Result |
|---|---|
| Linux `ctest` | 68 of 68 |
| Linux `ctest` with ASan and UBSan | 66 of 66, no report of a memory error |
| `cargo test` in `remote/` | 55 of 55, and 3 more with a desktop service |
| Bare in the VM | 23 of 23 |
| Windows `ctest` | 67 of 67, the build has no warning |
| Session tests: open, look, drag in X11 and Wayland, screen reader | all passed |
| Alpine container | 60 of 64. The causes of the other four are in "Phase 9" |

**Systems where the package started.** With a picture of the window: Debian 12 and 13, Ubuntu 22.04, 24.04 and 26.04, Linux Mint 22,
Fedora 43 and 44, openSUSE Tumbleweed, Rocky Linux 9, Arch, Void and Alpine. Only with `--version`: Gentoo and Debian 13 on arm64. These
are containers with the kernel of the VM and a software renderer, so real drivers and real desktops are not tested.

**Main decisions.** The full list is in "Decisions".

- Vulkan is necessary, because Bare draws with it. Without a driver a message names the packages (53, 83).
- One build in Ubuntu 22.04 for all systems with glibc 2.34 or later. Alpine has its own build (52, 88).
- libmpv and ffmpeg come from the system. There is no VLC on Linux (71, 72).
- The keyring keeps passwords. Without it a password stays only until the app closes (62).
- Windows shares and MTP phones: the system mounts them (68).
- Packages change no setting of the system. The default file manager is opt-in (78).

The gaps and their reasons are in "Gaps". The points for the owner are in "For the owner".

## State

- Last finished step: phase 10. The plan is done. After it, the branch took two other branches (see "After phase 10").
- Next step: the merge (see the task list, milestone 21), then a test on a real computer.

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
36. The icons of the window come from `res/icons-linux.ttf`. `tools/linux/make_icon_font.py` makes it from Fluent UI System
    Icons (MIT, commit `acc9fdaa`). A new icon in the app needs a row in that script.
37. The platform area "font" finds installed fonts with fontconfig, which it loads at run time. It gives one font for each
    block of 256 characters that Inter does not have.
38. `src/words.h` has the words that are different on each system: "Trash", "Computer", "link". The Windows text is the same
    as before. Examples of paths come from there too.
39. The platform area "apps" and `src/ui_props.c` give two sheets that Windows has in its shell: Properties (with the
    permissions) and "Open with".
40. The menus on Linux do not have: more options, the shell prompt, Share, previous versions and the two cloud actions. The
    settings do not have: dialogs of other apps, all users, the capture of Explorer windows, the notification area and the
    folder jump.
41. The terminal pane starts `$SHELL`. "Follow folder" does not go to a path with control characters.
42. A name with control characters or wrong bytes shows a replacement character. The name on the disk does not change.
43. A captured picture needs no X server: SDL has an "offscreen" driver, and lavapipe draws.
44. One thread closes the folder watches: the kernel can need 0.6 seconds to close one, and the window must not wait.
45. `check_plat` counts the lines with a fixed backslash in each file, against a list. A new one stops the build.
46. The tests in the VM run while a loop with low priority keeps its CPUs awake (see "The clock of the VM").
47. A copy writes to a file without a name (`O_TMPFILE`) where the file system can. A killed copy then leaves nothing. A move to
    another drive removes the sources after the copies are on the disk, and a source that changed stays.
48. Bare keeps the end of a key chord for the next frame. A slow frame saw Ctrl+C as "C" before.
49. A drop from another program on the same drive moves the file, as on Windows. SDL gives the files at the end of a drop only,
    so the window shows no mark during the drag (phase 7 changes this for X11).
50. A delete stops at a folder where another drive is mounted, and keeps the files of that drive.
51. The install sheets start the package manager with `sudo` or `doas` in a terminal window. The user types the password there.
52. The packages come from a container with Ubuntu 22.04, but no program can need more than glibc 2.34 (Rocky Linux 9). `build.sh`
    stops when a program needs more.
53. The packages need the Vulkan loader, because Bare draws with the GPU interface of SDL, which is Vulkan on Linux.
54. The app identity is `conqueror`. The project has no internet domain, so the AppStream name is `conqueror.desktop`.
55. ripgrep comes with the packages (the static build of its project). `helpers.sh` checks each download with SHA-256.
56. `7z.so` comes from the 7-Zip source with its own makefile, without assembler files: the C code of 7-Zip has the same
    functions. The adapter stays one file for both systems (`src/plat/win/arc7/adapter.cpp`).
57. Linux extracts links and Unix permissions, and writes both in ZIP, 7z and tar. Windows still refuses links. A link is made
    after all files, and only when its target stays in the target folder. The rule is stricter than necessary for some
    correct links (`a/../b`): the result names each link that was refused.
58. Quick look shows page one of a PDF and the text of an Office file through `ConquerorDoc`, because Linux has no preview
    handlers. This also helps Windows when no preview handler is there.
59. The drive list does not show a mount below a hidden folder, and a mount gets one second to answer. A mount that does not
    answer is not in the list until it answers.
60. A list of files shows a line break or a wrong byte in a name as one sign (the tools, the delete sheet, the hashes).
61. `remote/` has one module `win` with two files: `win.rs` and, on Linux, `unix.rs` with the same functions. So the other
    modules are the same on both systems.
62. The Secret Service keeps passwords. Without it, and in portable mode, a password stays in the process until the app closes.
    Before this change, a portable Conqueror could not sign in with a password at all, also on Windows.
63. The keyring takes the part of Windows Hello for the network: a random key in the Secret Service signs the challenge.
64. mDNS has its own responder (`mdns-sd`) and works beside Avahi. It leaves out the bridges of containers and virtual machines.
65. An open Wi-Fi network, or a connection in the firewall zone "public", is a public network (NetworkManager).
66. A file from another computer or a download gets `user.xdg.origin.url`, as in browsers.
67. The network keeps the name rules of Windows on Linux, because the other computer can have Windows.
68. A share with a UNC path (`smb://`) and MTP are not in this version. The message tells the user to mount it with the system.
69. `ConquerorRemote` is built with glibc in the old container, not as a static musl program: so `.local` names and the name
    services of the system work.
70. The player has one window on Linux. libmpv draws the picture into memory (`mpv/render.h`), one thread in `src/play/picture.c`
    takes it, and Bare shows it as an image. This works in X11 and in Wayland. The cost: the processor scales the picture.
71. libmpv comes from the system (`libmpv.so.2`, mpv 0.35 or later). Ubuntu 22.04 and Rocky Linux 9 do not have it. There,
    the sheet of Play offers to install mpv, and each `mpv` program works.
72. No VLC on Linux: the helper needs a window inside a window, which Wayland does not have. The settings do not show VLC.
73. "Up next" of the player ignores subfolders (`directory-mode=ignore`), on both systems.
74. The hardware encoders of the video editor also use VAAPI (H.264, HEVC, AV1), on the first card.
75. SDL3 can only receive a drag. `src/plat/sdl/drag_x11.c` (XDND 5) and `drag_wayland.c` (a data source with its own pointer
    and event queue) start one. Both load the system libraries at run time, as SDL does.
76. A tab goes to another window as a file with a name that does not exist (`/conqueror-tab/<token>`), because SDL gives a
    program only files and text. In X11 only a window of Conqueror can get it. In Wayland another program can get it too,
    but it finds no file, and the tab stays where it is.
77. A virtual KWin tests Wayland with a real pointer, because Weston 16 has no X11 backend.
78. `ConquerorOpen` is the launcher on Linux too. D-Bus starts it as `org.freedesktop.FileManager1`, and it stops after two
    minutes without a call. The setting writes one D-Bus file and one line of `mimeapps.list` in the folders of the user, and
    `:fm off` puts the old line back. No package puts a D-Bus file in the system: the setting is opt-in.
79. "Show in folder" first asks each open window (`show-<pid>` sockets in the runtime folder). A window that shows the folder
    selects the item and comes to the front. Only when no window has the folder, a new window opens.
80. The menu and the desktop start `conqueror --open <path>`. A path opens a window of its own and leaves the saved tabs alone.
81. The dark look, the accent colour, high contrast and "no motion" come from the desktop portal, and from `gsettings` when
    there is no portal. "No preference" is light, except with a GTK theme with a dark name. With no answer, Conqueror is dark.
82. Linux has no palette for high contrast, so Conqueror uses black and white with a strong colour for the selection.
83. Conqueror draws with Vulkan only. Without a Vulkan driver, a message names the packages to install.
84. The administrator step is not in the UI for the Trash, for a clean and in an AppImage (root cannot read its files).
85. Error texts have words on Linux ("The disk is full") and not the number of Windows.
86. "Recent" on Home reads `recently-used.xbel`, the list that GTK and Qt programs write.
87. arm64 has a cross-build: the same Ubuntu 22.04 container with the cross compiler and the arm64 libraries. No emulator builds.
88. Alpine: Conqueror is built in an Alpine 3.22 container. `ConquerorRemote` is one static program there, because the Rust compiler of
    the other container cannot start in Alpine. Its `.local` names come from its own responder, not from the system.
89. The threads of the musl build have a stack of 8 MB (a link option). The default is 128 KB, and 7-Zip crashed with it.
90. `packaging/linux/all.sh` makes all packages with one command.
91. Screen readers: `src/backend/atspi_linux.c` in Bare gives the same tree as on Windows (UI Automation) to AT-SPI. It starts only when the
    desktop says that a screen reader is there, so without one it only waits for a message.
92. A list gives only the items on the screen to a screen reader, each with its position and the size of the list.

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
- `rules` failed in 1 of 48 runs. See "The clock of the VM".
- Faults that the tests found, now corrected: characters above U+FFFF in the editor, a missing end mark in the text
  conversion, a crash in `plat_file_attr_tag`, the search index for `/`, and an empty hidden folder that an export left
  when it could not write to the target folder.

### Phase 0, in the VM

- Bare builds, and 23 of 23 Bare tests passed.
- The package setup ended without an error. The VM started again with the new kernel (7.3.9), and the disk has 58 GB.
- `podman run --rm debian:12 true` gave exit code 0.

### Phase 3, in the VM (22 December 2026)

- Seen in captures and correct: Home, Details, Thumbnails, Tree, Settings, Ctrl+K, Nexus (Home and a folder), Normal (dark
  and light), the terminal pane, the right-click menu, Properties and "Open with".
- Navigation, seen in captures: an empty folder, a nested folder, a typed path that is not there, a start with a missing
  path (it shows Home), Back and Up. Names with a line break, a wrong byte, Cyrillic and Japanese are correct.
- A folder with 100,000 files: the first rows after 90 to 94 ms, all rows after 179 to 192 ms (three runs of `test_linux`
  with `CONQUEROR_BIG_DIR`).
- `ctest`: 58 of 58 tests passed or skipped (`clean_run` waits for `ravager`).
- With ASan and UBSan: see phase 3 below in this list.
- Faults that the tests found, now corrected: a rename could show as "added" when the reader was between its two events,
  and the window could wait 0.6 seconds when it left a folder.

### Phase 4, in the VM (22 December 2026)

- `test_fileops` on tmpfs and on ext4: 1,686 checks, no failure in each. It kills a process during a copy and a move (17 and
  16 of 36 processes were killed in their work): no file was lost and no half file was there. It fills a small disk, cancels
  in a file of 200 MB, and copies links, a pipe, permissions, times, attributes, a sparse file and a name with wrong bytes.
- In an X11 session (Xvfb and xfwm4) with real programs: copy and cut between Conqueror and Thunar, Files and Dolphin, in both
  directions. A drop from Thunar. Paste of a plain file list and of text.
- In the same session: rename, New folder, Trash, permanent delete, "Keep both", and Undo of each one that has it.
- Not tested: eject and a removable drive (the VM has none), a share that disconnects, and `pkexec` (nobody can type a password).

### The first packages (22 December 2026)

`tar.gz` 9.0 MB, AppImage 9.3 MB, `.deb` 7.1 MB, `.rpm` 7.7 MB, Arch 9.1 MB. `tools/linux/test_distros.sh` passed on Debian 12, Rocky
Linux 9 and Arch: install, `--version`, a capture with the list of files, removal. The other systems follow in phase 9.

### Phase 5, in the VM (22 December 2026)

One real action with each tool, seen in a capture or on the disk. All folders were disposable.

| Tool | Action | Result |
|---|---|---|
| Archives | Opened a ZIP and a tar.gz as folders, made `Projects.zip`, extracted the tar.gz | The files are on the disk |
| Search | `ext:jpg view`; "hello" in contents with ripgrep | 8 pictures; `main.c`, line 4 |
| Sizes, Tree | Folder sizes in the list, `:view tree` | Correct for the fixture |
| Terminal | `echo $((6*7)) && pwd` | 42 and the folder |
| Editor | `:coder main.c` | Colours, line numbers, LF, UTF-8 |
| Git | Column, strip, a commit with its diff, Tools > Dashboard | Correct for the fixture |
| Compare, duplicates, hashes | Two folders, 7 equal files, one file | Correct; MD5, SHA-1 and SHA-256 shown |
| Tags, workspaces | A tag with a red label; `:workspace save work` | Shown |
| Rules and Lua | A rule for new `*.txt` files with a Lua step, after the review and the check | The file moved, the log has "Moved 1 item" |
| Plugins | `:plugin new` | The Age column of the sample shows |
| Quick look | A picture, text, a song (it plays), a PDF, an ODT | Shown |
| Photo details | A title for a JPEG | `ffprobe` reads the new title |
| Image convert | A JPEG at 100% | The second file is there |
| Document preview | PDF and DOCX | Shown |
| Clean | A scan of a fixture with `node_modules` and `target`, then Clean | Both folders are in the Trash of that drive |

- `ctest`: 61 of 61 tests passed. New: `arcengine`, `arclinks` (88 checks: links and permissions against the `tar` program, and
  links that try to leave the folder), and a mount without an answer in `linux`. `clean_run` now runs with the real `ravager`.
- Windows after this phase: the build has no error, and 65 of 65 tests passed (`gitedit` needs 112 seconds, more than my first
  limit of 90 seconds, so it ran alone).
- Not tried in the window: the Git history edits (their test `gitedit` passed), the batch rename, saving in the editor (`edfile`
  passed), and the sync of two folders (`compare` passed).

### Phase 6, in the VM (23 December 2026)

- `cargo test --locked`: `remote/` 55 of 55 passed (3 more need a desktop service, see below), `context/` passed. `ctest` runs
  both, and `remote` and `net` (the C client against the real process) passed.
- Real servers in containers (`tools/linux/servers/run.sh`): SFTP (OpenSSH), FTP (vsftpd), WebDAV (Apache) and S3 (rclone).
  27, 25, 25 and 25 checks, no failure: host key, wrong password, sign-in, folder, upload of 3 MB in parts, a read from an
  offset, rename, delete.
- In the window: SFTP with the host key and the sign-in sheet, a file from this computer to the server, a folder to WebDAV,
  a file from the server to this computer, New folder on the server. The files were on the disks.
- `tools/linux/test_desktop.sh`: a password in a GNOME keyring (a private one), text to `xclip` in an Xvfb, and mDNS passed.
- Downloads: aria2 loaded a 5 MB file, and yt-dlp loaded a video from a page. Both files have the mark of the internet.
- Two computers of the network: only the Rust test (two identities on this computer: pair, send, share, sync). No second PC.
- Not tried: ADB with a phone, and KDE Wallet.
- Windows: 65 of 65 tests passed. The first build stopped at `cargo deny` (the license BSL-1.0 was not in the list). After the
  correction the build had no error, and `ops`, `remote`, `net`, `remote_rust` and `context_rust` passed again.
- The new packages started in Debian 12, Rocky Linux 9 and Arch, and all their libraries were there.

Errors that this phase found, also in the Windows version:

1. An upload to S3 always failed at the end, because the size came from the empty body of the answer to HEAD.
2. A paste into a remote folder failed with error 0x4CF, because a buffer had the size 0.
3. A remote folder did not show the result of a transfer or a delete until Refresh.
4. A portable Conqueror could not sign in with a password (decision 62).

### Phase 7, in the VM (23 December 2026)

- `ctest` for media, player, covers, visualiser and video editor: 8 of 8 passed. `vedit_export` makes H.264, HEVC and AV1
  files with the ffmpeg of the system (510 checks).
- The player in Xvfb (`--mute=yes`): a moving picture (25 frames each second, 0 dropped), the controls over it, pause, keys,
  full screen and back, picture in picture, the options, and the visualiser with a song. The file list shows the progress.
- The video editor: a click on Export made `clip (edited).mp4` (H.264, 640x360, 4.0 s, AAC). `ffprobe` read it.
- Drag out of the window in X11: a file into Thunar (move), into a GTK 3 program (copy, name with spaces and "ä"), into a
  second Conqueror (move), and Esc. A tab into another window, and to the free desktop. In Wayland (KWin): files into a GTK 3
  program, a tab into another window, and to the free desktop. `tools/linux/test_drag.sh x11` and `wayland`: 2 of 2 drops each.
- Windows: the build has no error, and 65 of 65 tests passed.
- The player in Wayland and a drag from an archive came later: see phase 9.

SDL3 forgot the release of the button when the pointer was over another program, and then it ignored the next click. The
drag code sends SDL one more release (`drag_x11.c`).

### Phase 8, in the VM (23 December 2026)

- `tools/linux/test_open.sh`: 17 of 17 checks. The setting goes on and off, `xdg-mime` knows it, D-Bus starts the service,
  `ShowItems` and `ShowFolders` open windows, a second item goes to the same window, and `gio open` and `xdg-open` work.
- `tools/linux/test_look.sh`: 6 of 6 checks with a small portal program: dark, light, accent, high contrast and motion change
  while Conqueror runs.
- Scale 1, 1.5 and 2: captures in X11 (Xvfb, `Xft.dpi`) and in Wayland (virtual KWin). The text is sharp and the window has
  the same logical size. Weston 16 (headless): captures at 1 and 2. Weston has no scale of 1.5.
- Keys only: open, back, select, the context menu, the sidebar, Settings, rename and the palette.
- Windows: the build has no error and no warning, and 65 of 65 tests passed.
- Without a Vulkan driver a message shows. Without a screen, the message goes to the standard error.

A virtual KWin ignores its own `--scale`: it only makes the output larger. `kwin_session.sh` sets the scale with
`kscreen-doctor`.

### Phase 9, in the VM (23 December 2026)

`packaging/linux/all.sh` made 11 packages: `.tar.gz`, AppImage, `.deb`, `.rpm` and an Arch package for x86_64 and for arm64, and a
`.tar.gz` for Alpine. The programs for glibc need 2.34 at most.

`tools/linux/test_distros.sh` installs each package in a container, starts the app under Xvfb, makes a picture and removes the package.
A container uses the kernel of the VM, and the picture comes from the software renderer of Mesa. So this checks the libraries and the
packages. It does not check real drivers, a real desktop or a real session.

| System | Package | Result |
|---|---|---|
| Debian 12, Debian 13 | `.deb` | installed, picture of the window, removed |
| Ubuntu 22.04, 24.04, 26.04 | `.deb` | installed, picture of the window, removed |
| Linux Mint 22 | `.deb` | installed, picture of the window, removed |
| Fedora 43, Fedora 44 | `.rpm` | installed, picture of the window, removed |
| openSUSE Tumbleweed | `.rpm` | installed, picture of the window, removed |
| Rocky Linux 9 | `.rpm` | installed, picture of the window, removed |
| Arch Linux | Arch package | installed, picture of the window, removed |
| Void | `.tar.gz` and AppImage | installed, a picture of each, removed |
| Gentoo | `.tar.gz` and AppImage | only the start with `--version`: the image has no Xvfb, and a build of it takes hours |
| Alpine | musl `.tar.gz` | installed, picture of the window, removed |
| Debian 13 on arm64 (qemu-user) | `.deb` | installed, only the start with `--version`, removed |

- Void failed two times first. Its container has no `tar`, no `gzip` and no X11 client libraries. The test installs them now, and
  README.md names the libraries for the `.tar.gz`.
- Tests of the C code in an Alpine container: 60 of 64 passed. `vedit_cut`: ffmpeg 6.1 writes the key times of one MKV fixture 21 ms
  late, and the limit of the test is 2 ms. `commands`: Alpine has no `/usr/bin/true`. `edfixture`: its variable for the fixture was not
  set. `clean_run`: the scan ended before the test could stop it.
- Screen readers: `tools/linux/test_a11y.sh` passed. It reads the tree, names, states and positions, selects and opens an item,
  presses Back, and reads and changes the text of the palette.
- Unusual names (`tests/test_names.c`): line breaks, bytes that are not UTF-8, names that Windows refuses, and more. They pass
  through list, copy, rename, the state database and delete on Arch and Alpine.
- A drag of a file out of an archive into a GTK program: the program got the right bytes (X11).
- `:fm on` from the AppImage: the setting names the AppImage, and `ShowItems` through D-Bus opened a window with the item selected.
- A double-click on a folder at scale 1.5 in Wayland opened that folder. The player in Wayland played, paused, moved and closed with Q.

### Phase 10 (23 December 2026)

- The numbers are in "Report". `edfixture` needs `CONQUEROR_TEXT_FIXTURE`. Without it, the test fails on each system.
- `tests/test_names.c` first failed on Windows for two reasons. The test did not start COM. And the Shell of Windows removes a space
  at the start of a name when it copies, as Explorer does, so the test uses that name only on Linux.
- An old build folder of Bare did not compile SDL after an update of the C library. A new folder did.
- A capture on Windows shows the same window as before.
- `remote_rust` failed one time: a test waited 300 ms for a listener. It now waits until the listener answers. Two full runs passed.
- The final packages were made again after the last change of the packages. Debian 13, Fedora 44, Arch, Void, Alpine and arm64 passed
  with them. The other nine systems passed with the packages of phase 9, which have the same program code.
- The screen reader test changed the desktop settings of the VM user: `toolkit-accessibility` became true. The key is back at its
  default. Now the test scripts keep such settings in memory (`GSETTINGS_BACKEND=memory`), and the settings file did not change in a new run.
- The build containers stay in the VM (`podman images`), so `all.sh` can run again. `~/build-conqueror` has the builds.

### After phase 10 (23 December 2026)

The branch took the commits of `ui-redesign-liquid` (also in Bare) and of `instant-files`, with the work of the sessions that made them.

- Redesign, seen in captures on Vulkan: the glass, its edge, the liquid and the blur, in the dark and the light look. Also Clear, Frosted,
  Compact, Ember, Paper, Nexus, Normal, Tree, thumbnails, and rows that scroll below the header. The desktop gives no picture to the
  glass in these captures. After the waves, the CPU use falls from 110% to between 0 and 20%.
- The level of the sidebar now uses the longest mount point of the path. A capture showed 3% for a mounted disk and 70% for `/`.
  A drive that the list does not show (tmpfs) has the level of the drive above it.
- Corrected, also for Windows: after a live change from Liquid to Normal or Paper, the rows started too low and had no headings.
- Instant files: `instant` and `instant_fs` passed, and `tools/test_instant.py` passed with kills, a full disk and lost drives. In a
  window, a copy of 72 MB from a source that was made slow showed all its files at once, the helper continued after the window closed,
  and all files were equal.
- Corrected in the watcher of Linux: under load, one rename could show as "removed" and "added" (2 of 32 copies of the test). Now 96 of
  96 copies pass.
- Corrected in a Rust test (`pair_and_send`): it looked for a record before the receiver removed it.
- Linux `ctest`: 68 of 68, and 66 of 66 with ASan and UBSan. Windows: 67 of 67, and the build has no warning.
- Not taken: the text "What you are" and `docs/notes/features.md` and `testing.md`, which are only in `master`, and the rows for the code map
  of the two branches.
- All 11 packages are new, with `ConquerorInstant` and `fuse3` as a recommended package. They passed on the 15 systems (Gentoo and arm64
  only with `--version`). The first build for Alpine failed, because musl has no lock that prefers the writer. The code now asks for it
  only with glibc. On Alpine, `instant` and `instant_fs` then passed three times (with GNU `coreutils`, which the test needs for `df`).
- The session tests passed with the new design: open, look, screen reader, and drag on X11 and Wayland.
- Not tested: instant files from a camera, a phone or a server, the look "Opaque" of the glass, and a separate disk for `/home`.

### The merge with master (23 December 2026)

- `master` went into `linux-port` first. 40 files had conflicts. The texts have the wording of `master`, and the words of the system
  come from `src/words.h`. An error text on Linux is now in brackets, for example "(No space left on device)".
- "What you are" is new on Linux: it reads the home folder, other disks and the names of the applications in the menu. A scan in the VM
  read 209,673 files and found a title. The first try found no files, because it did not know the home folder. The terminal had the same
  fault when it started from Home. Both are corrected.
- Corrected, also for Windows: the history of the cleans read a wrong value for a clean with one item, which can end the program.
- `treecache` crashed once in a test run. The cause was a real fault of the watcher on Linux: a change in a subfolder was lost when it
  came after the start and before that folder had its watch. The Tree view then stayed wrong. A new test lost 40 of 40 such changes
  before the correction and none in 72 runs after it.
- `persona` and `check_text` now run on Linux too: 70 of 70 tests, and 68 of 68 with ASan and UBSan. Windows: 69 of 69.

### The disk manager (23 December 2026)

`src/plat/linux/disks.c` reads the list from one `GetManagedObjects` call of UDisks2. `disks_session.c` makes the plans and calls UDisks2.
`disks_admin.c` is the job of `ConquerorAdmin` for `partclone`. Two tests examine them:

- `test_linux_disks` uses a small UDisks2 of its own on a private bus. It needs `dbus-daemon`, and it touches no disk.
- `tools/linux/test_disks.sh` uses the real UDisks2 on loop devices that it makes. It must be root.
  `tools/linux/disks_guest.sh <build folder>` runs it without root on the PC: a qemu guest in a rootless podman container.
  The first run downloads about 2 GB of Arch Linux packages, and a full run took 31 minutes in the Arch VM.

The real programs showed these points, which the small UDisks2 did not:

- `Block.Rescan` on a full disk makes the kernel remove all partitions and add them again. A list in that time is not complete, so
  Conqueror asks for a rescan of the partition only, and it waits for a table that stays.
- udev reads a new partition in steps. For a short time UDisks2 shows it without its GUID.
- `ntfsresize` marks the volume for a check by Windows. The kernel then refuses the mount, and `partclone.ntfs` refuses the copy.
  UDisks2 `Check` does not see this mark. Conqueror does not remove it, because the mark protects the files.
- The new size of a FAT32 volume removes its label from the boot sector, and `fsck.fat` calls this an error. Conqueror writes the label again.
- `partclone.chkimg` has no option `-q`.

Decisions: a btrfs is not cloned, because Linux cannot keep two copies with the same ID apart. A disk that the running system uses is
only for reading. Moves of partitions (`allocate`) are not there.

The trial of the move engine: `src/engine.rs` of disk-manage 0.6.6 compiles for Linux without a change (with `clone`, `guid`, `ntfs`,
`bitlocker`, `gpt` and `lang`). A `Dev` for Linux with a simulated write cache lost power at random points: a random part of the sectors
without a flush was lost, and the journal continued the move. The results:

- On disk files: 502 stops with ext4, 503 with NTFS and 250 with xfs. All bytes that the engine copies, the table and the other partition
  were equal after each move. For NTFS, the engine leaves out free clusters.
- A control run without the flush failed in 6 of 6 runs, as it must.
- On loop devices in the qemu guest: 95 stops with ext4 and 80 with NTFS. After that the kernel mounted each volume, and its 81 files were
  equal. The run with xfs on a loop device was stopped before its end, because it was too slow.

Conqueror does not use the engine. Before that it needs: the new place of the partition in the kernel (BLKPG), a journal folder that is not on
the moved disk, the `inner` moves of `allocate`, a test with a real power loss, and a rule against a mount by udev during a move.

### The clock of the VM

An idle CPU of this VM can wake late. A small program without code of Conqueror measured timers that were up to 192 ms late,
and test copies side by side lost up to one second. The timers are exact (at most 11 ms late) while the CPUs have work. With
CPUs that stay awake, 45 of 45 copies of `edwatch` and `rules` passed. Without that, about one of four failed. So this is a
property of the VM.

## Gaps

- `plat_path_from_id`: Linux has no call for this. The editor follows a renamed file by the names in the folder watch.
- Disk manager: the health of a real SATA disk, the password question of a real desktop, a real USB stick and a disk with bad sectors were
  not tried. The SATA disk of qemu has no SMART data for UDisks2.
- Preview handlers, the shell menu, previous versions, cloud marks: Linux has no such service.
- Screen readers: the test uses the library that Orca uses, not Orca itself. The rectangle of a single character in a text field is not there.
- When a user removes the package with the setting on, the D-Bus file stays, and "Show in folder" of other programs finds no
  program. Turn the setting off first. `install.sh remove` of the `.tar.gz` removes the file itself.
- Emoji show as an empty box, as on Windows: Bare draws outline fonts only.
- TIFF pictures: Conqueror reads their size, but it does not show them.
- Metadata of PNG, TIFF and WebP pictures cannot be changed.
- VAAPI: this VM has no card with it. The tests check the arguments and the change to the processor, not a real encode.
- A drag with the right button drops like the left button, without the menu (Move here, Copy here): SDL has no menu for this.
- In Wayland, Esc during the drag of a tab opens the tab in a new window: Wayland does not tell Esc from a drop on nothing.
- ConquerorPlayer: one time in 32 closes in a virtual KWin it did not end after the desktop stopped. Its main thread
  waited in a futex, and the reason is not known. Four series (30 closes, some with a debugger) did not show it again.
- Gentoo and arm64 have only a start with `--version`, no picture.
- Not tried because there is no device or no second person: eject and a removable drive, a share that disconnects, `pkexec` with a
  password, ADB with a phone, KDE Wallet, and the network between two computers (only its Rust test ran).
- Not tried in the window, but their tests pass: Git history edits, batch rename, a save in the editor, the sync of two folders.
- `vedit_cut` fails with ffmpeg 6.1 in Alpine (one MKV fixture).
- In Alpine, `.local` names come from the own responder of Conqueror only.

## For the owner

1. The merge into `master` is done (23 December 2026). The packages in `dist-linux` are from before the merge. Make them again.
2. Start the package on a real computer with a real desktop. The packages are in `Conqueror-linux/dist-linux`, which is not in Git.
3. Give a contact address for the packages. The `.deb` has `conqueror@localhost` as the maintainer now.
4. With the setting "default file manager" on, turn it off before you remove a package.
