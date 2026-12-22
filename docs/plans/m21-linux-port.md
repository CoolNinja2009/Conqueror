# Milestone 21: Linux version

Owner request, 2026-12-22. A complete Linux version, built for many distributions, and very near to the later macOS version.
One lead session does this plan without the owner. The owner is away: nobody answers a question.

## 1. Rules for the run

1. **Never wait.** Do not ask a question and do not open a question dialog. Decide, and write the decision in one line in `docs/notes/linux-log.md`.
2. **Continue, do not restart.** Read `docs/notes/linux-log.md` first. It tells the last finished step. Start at the next one. When the file is not there, start at phase 0.
3. **Three attempts.** When a step fails three times, write the error and the reason in "Gaps" of the log. Hide the control in the UI, and continue.
   Two items have no such exit: phase 1 and phase 3. Without them there is no app.
4. **A denied action stays denied.** Do not do it in a different way. Write it in "For the owner" and continue.
5. **Save often.** Commit after each step on `linux-port`. Update the log in the same commit. A stop of the session then loses one step at most.
6. **Windows stays correct.** After each phase that changes shared code, build Windows and run its tests. Repair a new failure before the next phase.
7. **No password.** Do not type, search or read one. No step needs `sudo` in the VM: the setup of the owner did that part.
8. Do not push to GitHub or another public place. Do not merge into `master`. The local Git repository in the VM is permitted.
9. The rules of CLAUDE.md and AGENTS.md apply: the map, STE, plain UI words, no assistant names in commits.

### Agents and sessions

- The lead session does the work itself, one phase after the other. Sonnet is enough for most code. Use a stronger model for phases 1, 3 and 7.
- At most two other sessions work at the same time, and only on files that no other session changes. Two pieces fit:
  **the Rust helper** (`remote/`, phase 6) and **the packages** (`packaging/linux/`, phase 9). Each has its own worktree and branch from `linux-port`.
- Start one only when the lead has other work that can continue. A short brief is enough: the phase number, this file, and rule 1 to 9.
- No review fan-outs and no research groups. One subagent for a search is permitted.
- When the context of the lead becomes long, the log is the handover. A new session can continue from it.

## 2. The machines

| What | Value |
|---|---|
| Windows source | worktree `..\Conqueror-linux`, branch `linux-port`. Base: `master` when it contains commit `dd4af7e`, else `m15-18` |
| Bare | worktree `..\Bare-linux`, branch `linux` |
| Ravager | the branch `conqueror-integration` in `..\Ravager-conqueror` (Go, already runs on Linux) |
| Linux PC | VirtualBox VM "Arch": 8 processors, 12 GB, a 30 GB disk, 3D on. SSH: `ssh conqueror-arch` (127.0.0.1:2222) |
| Start | `VBoxManage startvm Arch --type headless`. Stop it at the end with `controlvm Arch acpipowerbutton` |
| Source in the VM | `git init --bare` in `~/conqueror.git`, then push from Windows. Build in `~/build-conqueror`. Edit on Windows only |
| Disk | Keep 5 GB free. Use one distribution container at a time and remove its image after the test |

Change nothing else in the VM and nothing in the VirtualBox settings. The snapshot `before-linux-port` is for the owner. Do not restore it.
Do not run a Windows build and a VM build at the same time: the PC has 32 GB for both.

## 3. Decisions

| Subject | Decision |
|---|---|
| Text and paths | Keep `wchar_t` in the app. On Linux it has 32 bits. `src/plat/posix/` changes paths to and from UTF-8 at the system call. This avoids a change of about 4,000 places, and macOS can use the same code |
| Names that are not UTF-8 | A wrong byte 0x80 to 0xFF becomes U+DC80 to U+DCFF, and back. No name is lost. `fs`, `db` and the pipes need a test for this |
| `PlatChar` | `wchar_t` on Linux. The macOS preview keeps `char` until its own port |
| Windows C functions | `src/plat/plat_compat.h` gives `_wcsicmp`, `_snwprintf`, `_stricmp` and the others. `_snwprintf` keeps the result rule of Windows |
| `%s` in wide formats | It means wide text on Windows and narrow text on Linux. Change each one to `%ls`. This is a silent error, so search for all of them |
| `sizeof(wchar_t)`, UTF-16 | Check each use: SQLite `text16`, file formats, hashes, pipes, surrogates |
| Separator | `PLAT_SEP`, and helper functions for join, split and root. The code has about 280 fixed `'\\'` and more in text literals |
| Upper and lower case | Paths compare exactly. Search, sort and type-ahead ignore the case |
| Folder layout | `src/plat/posix/` has what macOS can share. `src/plat/linux/` has only Linux parts |
| Window | SDL3 in Bare, Wayland first and X11 as the second choice |
| Glass | Linux has no picture of the desktop behind the window. The backdrop is a gradient, or a solid colour in Normal |
| Icons | Segoe fonts must not ship. A script makes `res/icons-linux.ttf` from Fluent UI System Icons (MIT) at the same code points (about 100). Keep its license |
| Text fonts | Inter from Bare. fontconfig finds fonts for other scripts |
| State | `$XDG_STATE_HOME/conqueror`, the cache in `$XDG_CACHE_HOME/conqueror` |
| Pipes to helpers | Unix sockets in `$XDG_RUNTIME_DIR/conqueror`, mode 0600, with `SO_PEERCRED` |
| Delete | The freedesktop Trash, also on other drives (`.Trash-$uid`). Undo restores from it |
| Copy | `FICLONE`, then `copy_file_range`, then read and write. A move uses `renameat2` with `RENAME_NOREPLACE` |
| Changes | inotify. At the limit, read the folder again on a timer and tell the user one time |
| Drives | `/proc/self/mountinfo`, and udisks2 for eject. "This PC" becomes "Computer" |
| Open and Open with | `.desktop` files and `mimeapps.list` |
| Administrator | `pkexec` with the helper and a polkit file |
| Passwords | Secret Service. Without it, keep a password only until the app closes |
| Hashes, signatures, HTTP | mbedTLS (static), and libcurl loaded at run time |
| Player | `ConquerorPlayer` with libmpv, on X11 or XWayland |
| Default file manager | Opt-in: `xdg-mime` for folders and `org.freedesktop.FileManager1` |
| Not in this version | Open and Save dialogs of other apps (owner). Windows shell menu, preview handlers, goz, cloud marks, shadow copies, MTP through WPD |

The Open and Save dialogs are possible on Linux through a desktop portal. The owner decided to leave them out. Do not make them.

## 4. Phases

A phase is done when its gate passes. Write the result of each gate in the log.

**Phase 0. Start.** Make the worktrees, copy the repositories to the VM, and make the log. Check `ssh conqueror-arch true`, the free disk space, the
tools and `podman run --rm debian:12 true`. Ask the desktop app to keep the PC awake, when it has a tool for that.
When SSH fails, try for 10 minutes, then do all work that Windows can check (parts of phases 1 and 2) and write the reason first in "For the owner".
*Gate:* Bare builds in the VM, its tests pass, and `BARE_CAPTURE` gives a picture of an example through Xvfb and llvmpipe (`vulkan-swrast`).

**Phase 1. Shared text and paths.** `plat_compat.h`, the UTF-8 functions, the separator, the case rules, all `%s`. Work through `util.c`, `addr.c`, `fs.c`, `ops.c`
and then the rest. A new check in `tools/check_plat.cmake` finds `'\\'` and wide `%s` outside `src/plat/`, so they do not come back.
*Gate:* all Windows tests pass. `test_util`-type tests for names with spaces, emoji, new lines and wrong UTF-8 pass on both systems.

**Phase 2. Platform layer.** `cmake/linux.cmake`, then `plat/posix` and `plat/linux` in this order: base, text, time, sync, file, fsinfo, paths, proc, watch,
hash, http, fileop with Trash, pty, sockets, worker. The headers in `src/plat/` tell what each function must do.
*Gate:* the core tests of the list in `CMakeLists.txt` run on Linux. Each test that does not apply has its reason in the log. Run them also with
AddressSanitizer and UndefinedBehaviorSanitizer.

**Phase 3. The app starts.** The `ui_*.c` files, look, fonts, icons, themes. Replace a missing part with a `plat_*` function that says "not here", and hide its control.
*Gate:* captures of Home, Details, Thumbnails, Settings, Ctrl+K and Nexus look correct. Open them and look. Then navigation: an empty folder, a nested
folder, a path that is not there, Back and Up. Also a folder with 100,000 files, with the time to the first rows.

**Phase 4. Daily work.** Copy, move, rename, delete, Undo, conflicts, clipboard with Nautilus and Dolphin formats (`x-special/gnome-copied-files`,
`text/uri-list`), drop into the window, drives, eject, open, Open with, properties, permissions and symbolic links.
*Gate:* the file operation checklist in `docs/notes/file-ops-checklist.md` on ext4 and tmpfs, in fixture folders only. A test stops the copy in
the middle and checks that no file is lost.

**Phase 5. Tools.** Search with ripgrep, archives (`7z.so` or `7zz`), folder sizes, Tree map, Git, terminal pane, code editor, tags, compare, duplicates,
hashes, rules, Lua, plugins, workspaces, Quick look, documents (PDFium for Linux), and Clean with Ravager.
*Gate:* one real action with each tool, and its tests.

**Phase 6. Rust helpers.** `remote/` without the Windows parts: Unix sockets, Secret Service, SFTP, FTP, WebDAV, S3, ADB, the network, aria2 and yt-dlp. Also `context/`.
*Gate:* `cargo test --locked` for both, and a file copy to an SFTP server in a container.

**Phase 7. Media and drag.** Posters, song covers, the player, the visualiser, the video editor with VAAPI and software encoders. Then drag files out of
the window: SDL3 can only receive, so this needs XDND, and a Wayland data source when the needed window handles are there.
*Gate:* the player shows a moving picture without sound (`--mute=yes`), the editor exports a clip, and a drop into another X11 program works, or a gap is in the log.

**Phase 8. Desktop.** `.desktop` file, icon, AppStream file, the default file manager setting, one running app for "Show in folder", scale factors 1, 1.5 and 2,
keyboard-only use, high contrast and reduced motion. AT-SPI comes only when phases 0 to 9 are complete.
*Gate:* captures under Weston (Wayland) and Xvfb (X11) at the three scale factors.

**Phase 9. Packages for many systems.** Build in a container with an old glibc (Ubuntu 22.04), so one build runs on all of them. Make for x86_64: `.tar.gz`,
AppImage, `.deb`, `.rpm`, an Arch package and a `PKGBUILD`. Make the same for arm64 with a cross-build. Alpine (musl) gets its own `.tar.gz`.
No Flatpak: its sandbox stops too much of a file manager.
*Gate:* `tools/linux/test_distros.sh` installs the package, starts the app under Xvfb, makes a capture and removes the package again:

| System | Package |
|---|---|
| Debian 12 and 13, Ubuntu 22.04, 24.04 and 26.04, Linux Mint | `.deb` |
| Fedora (newest two), openSUSE Tumbleweed, Rocky Linux 9 | `.rpm` |
| Arch | Arch package |
| Void, Gentoo | `.tar.gz` and AppImage |
| Alpine | musl `.tar.gz` |
| arm64 Debian 13 | `.deb` under `qemu-user` (start and `--version` only) |

A container uses the kernel of the VM. So this checks libraries and packages, not real drivers. Write that in the result.

**Phase 10. End.** Full tests on Windows and Linux. Update CLAUDE.md, README.md, TASKS.md, HANDOFF.md and `THIRD_PARTIES.md`. Copy the packages and
`SHA256SUMS` to `dist-linux/` in the Windows worktree (not in a commit). Stop the VM. Then write the report.

## 5. When time or usage is short

The order gives a useful app early: after phase 4 it is a file manager, and after phase 5 most tools are there. When phase 4 is done, make a first `.tar.gz`, AppImage
and `.deb` at once, and make them again after each later phase. Then the owner always has something to start.

## 6. The report

The last message and the top of the log have: what works, the gaps with their reasons, the test results with numbers, the systems where the package started,
the decisions, and what the owner must do. Do not write "works" for something that no test or capture showed.
