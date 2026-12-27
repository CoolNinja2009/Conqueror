# Milestone 14: Git status, the terminal pane and file hashes

This plan is for the task list item "Git status column and branch in the address bar; the ConPTY terminal
pane; hashes in Properties."

## 1. Decisions

- Each part has one core module in `splorer_core` (no Bare, no Windows headers), so that the tests can
  check it, and one UI module. The Windows calls are in two new platform files.

| Part | Core | UI | Platform |
|---|---|---|---|
| Git | `src/git.c`, `src/git.h` | `src/ui_git.c`, `src/ui_git.h` | (none: it uses `plat_proc`, `plat_watch`) |
| Terminal | `src/term.c`, `src/term.h` | `src/ui_term.c`, `src/ui_term.h` | `src/plat/win/pty.c`, `src/plat/plat_pty.h` |
| Hashes | `src/hashes.c`, `src/hashes.h` | `src/ui_hashes.c`, `src/ui_hashes.h` | `src/plat/win/hash.c`, `src/plat/plat_hash.h` |

- The project has no libgit2. Conqueror runs `git.exe` (found on the search path) as a hidden child
  process. When there is no `git.exe`, the Git column and the branch do not show.
- All actions are commands in `src/ui_commands.c`: `:term` (the terminal pane, Ctrl+\`) and `:hash` (the
  hashes of a file). The menus and the palette run these commands.

## 2. Git

1. The root of a repository: the nearest folder, from the folder of the tab up to its drive, that has a
   `.git` item (a folder, or a file for a worktree or a submodule). A small cache keeps the answer for each
   folder. A folder outside a repository costs some attribute reads once. No process starts for it.
   Archives, remote folders, Home and This PC are never in a repository.
2. A worker thread runs
   `git --no-optional-locks -C <root> status --porcelain=v2 -z --branch --untracked-files=normal --ignored=matching`.
   `--no-optional-locks` keeps git from a write of the index, so the run does not change the repository
   and does not wake the watch again. A run that takes more than 20 seconds stops.
3. The parser (`git_parse`, tested) reads the branch headers (`branch.head`, `branch.upstream`,
   `branch.ab`) and the entries `1`, `2`, `u`, `?` and `!`. Each entry gets one state:

| State | From | Column text |
|---|---|---|
| Conflicted | `u`, or XY `DD`, `AU`, `UD`, `UA`, `DU`, `AA`, `UU` | Conflict |
| Modified | a change in the work tree (Y not `.`), or M, T or D in the index | Modified |
| Deleted | D (it shows only in the state of the folders above it) | (Modified for the folder) |
| Renamed | R or C in the index | Renamed |
| Added | A in the index | Added |
| Untracked | `?` | Untracked |
| Ignored | `!` | Ignored |

4. The state of a folder is the strongest state of the items in it (Conflict, then Modified, then Added
   and Renamed, then Untracked). A folder that git names as untracked or ignored (`dir/`) has that state,
   and all items below it have it too. An ignored file does not mark its folder.
5. The results are in a cache for each root. The UI thread owns the cache: the worker gives a new result
   to the UI thread, and `git_tick` puts it in place on the next frame. So the drawing reads the cache
   without a lock.
6. The worker watches the root of each repository that a tab shows (a watch of the subtree, names, size
   and last write). After a change, it runs the status again when no change came for 400 ms, and at most
   once in 2 seconds. A root that no tab shows for 30 seconds loses its watch and its result.
7. The Git column shows in the details view when the folder is in a repository. It shows a colored dot
   and the word of the state. Clean items have an empty cell. The column has a width that the user can
   change, as the other columns.
8. The branch shows at the end of the address bar (Normal) and after the trail (Liquid): the branch name,
   or "detached at" and the short commit, with "↑2 ↓1" when the branch is ahead or behind its upstream.
   A click runs the status again.

## 3. The terminal pane

1. `plat_pty` (Windows: `CreatePseudoConsole`, loaded at run time, so Windows versions without it show a
   message) starts the shell in a pseudo console, in a job object that ends the shell and its children when
   the pane closes. A reader thread reads the output into a byte queue. The UI thread feeds the queue to the
   terminal model on each frame.
2. The shell is PowerShell (`powershell.exe -NoLogo`), or `CONQUEROR_TERM_SHELL` when it is set, or
   `%ComSpec%` when PowerShell is not there.
3. The model (`term.c`, tested) is a grid of cells with a scrollback of 5000 lines. It reads UTF-8 and the
   VT sequences that ConPTY writes: the cursor moves (CUU, CUD, CUF, CUB, CNL, CPL, CHA, CUP, VPA), the
   erases (ED, EL, ECH), the inserts and deletes (ICH, DCH, IL, DL), the scroll region (DECSTBM, SU, SD,
   IND, RI), the colors (SGR: 16, 256 and 24-bit colors, bold, italic, underline, inverse), the modes
   (cursor shown, the second screen 1049, the cursor keys, bracketed paste), save and restore of the
   cursor, the title (OSC 0 and 2) and the answers to DSR and DA.
4. The pane is at the bottom of the main panel, below the files (and below both panes in the split view).
   The user drags its top edge to change its height (saved in `terminal.height`). Its size in cells follows
   the pane: `ResizePseudoConsole` runs when the number of columns or rows changes.
5. Input: a hidden text field takes the typed text (all keyboard layouts, dead keys and IME), and the
   terminal sends it to the shell. Enter, Backspace, Tab, Esc, the arrows, Home, End, Page Up, Page Down,
   Insert, Delete, F1 to F12 and Ctrl+letter go as VT keys. Ctrl+C copies when text is selected, else it sends
   Ctrl+C. Ctrl+V and Ctrl+Shift+V paste (in brackets when the shell asked for bracketed paste).
   Ctrl+Shift+C copies. A right-click copies the selection, or pastes when nothing is selected.
6. A drag of the mouse selects text. The wheel moves through the scrollback. New output goes back to the
   end.
7. The bar of the pane has: the shell name and the title, "Follow folder" (when it is on, a move of the tab
   to another folder sends `Set-Location` or `cd /d` to the shell), Copy, Paste, Clear, Restart (after the
   shell ended) and Close.
8. `:term` opens and closes the pane (Ctrl+\`). When the pane opens, the shell starts in the folder of the
   active tab (a folder on disk), else in the user's profile folder.

## 4. Hashes

1. `plat_hash` (Windows: BCrypt) gives MD5, SHA-1 and SHA-256 in steps.
2. `hashes.c` (tested) reads a file in parts of 1 MB on a worker thread and feeds the three hashes at the
   same time. It has a progress count and a cancel flag. It also has the check of a pasted hash: it removes
   spaces, takes upper or lower case, and tells which of the three hashes it is, or that none is the same.
3. Properties: Windows' own Properties window can not get a page of Conqueror without a shell extension.
   So the Properties command keeps the Windows window, and Conqueror's Hashes sheet is the hash part of
   Properties: `:hash` (Properties > Hashes in the context menu of a file, and in the palette).
4. The sheet shows the name and the size, and a row for each hash with a Copy button. A file of 512 MB or
   less starts at once. A larger file shows "Compute" first. While it runs, the sheet shows the progress and
   Cancel. A field takes a pasted hash and shows "Matches SHA-256", or "No match".

## 5. Tests

- `tests/test_git.c`: the parser on fixed text (branch, ahead and behind, detached, each entry kind,
  renames, names with spaces and non-Latin letters), the folder states, and a real run of `git` on a
  repository that the test makes under %TEMP% (skipped when there is no `git.exe`).
- `tests/test_term.c`: the model (text, wrap, CR LF, the cursor moves, erases, SGR colors, scroll region,
  scrollback, the second screen, resize, the answers to DSR), and a ConPTY run of `cmd.exe /c echo`.
- `tests/test_hashes.c`: the known values of "", "abc" and one million "a" for the three hashes, a file
  hash, the cancel, and the check of a pasted hash.

## 6. Done means

The Conqueror target builds with no warnings, ctest and check_plat pass, and a recording with scripted
keys (BARE_EVENTS) on disposable folders under %TEMP% shows the Git column, the branch, the terminal pane
with a command and its output, and the Hashes sheet.
