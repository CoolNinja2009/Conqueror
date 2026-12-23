# Repositories on Home

A programmer goes to a project in one click. Home shows the Git repositories that were used last, with the branch, a mark
for local changes and the time of the last use. This is the "Programmer" part of the profiles. The profile menu itself
is a later task.

## 1. What the user sees

- A block "Repositories" on Home, after Quick access, in Liquid, Normal and Nexus. It shows nothing when there is no
  repository.
- One row for each repository: the icon of the folder, the name, the branch, the path, "3 changes" with a dot, and the
  age ("2 hours ago"). A click opens the folder in the tab. A middle click opens it in a new tab.
- Six rows. "Show all" shows the rest (48 at most). The rows are in two columns when Home is wide.
- The right-click menu is the menu of a folder, with four more rows: Git timeline, Open with Code, Find in folder and
  Remove from this list.
- `:repos` shows Home with all rows and gives the keyboard to the first row. `:repos <name>` opens the repository with
  this name. `:repos remove [folder]` removes a repository from the list.
- Settings > Layout, group Home: "Repositories" (`home.repos`, on).

## 2. Decisions

1. **The time of a row is the later of two times**: the last visit in Conqueror, and the last write of the HEAD log of
   Git (`logs/HEAD`: a commit, a checkout, a pull, a clone). The file time needs no process, and it also finds the
   work that was done in an editor or a terminal.
2. **A visit counts for the whole repository.** The root is the nearest folder above that has `.git`.
3. **A worktree and a submodule are rows of their own** when a tab opened them. The scan does not add them.
4. **A removed repository comes back when a tab opens it again.** Pins, old history and the scan do not bring it back.
   Undo (Ctrl+Z) also brings it back.
5. **"Clear recent locations" also clears this list**, because it tells where the user was.
6. **A single click opens a row, also in Normal.** The task of the block is one click.
7. **The temporary copies of "Open at commit" are not repositories of the user.** The list ignores them.
8. **Untracked files count as changes.** An ignored file does not.
9. **Without `git.exe`** the list works with name, branch and time. Only the change mark is not there.

## 3. Where the repositories come from

| Source | Time that it gives |
|---|---|
| The table `repositories` (visits of earlier runs) | The visit |
| The history of locations (`history` in `state.db`, 100 folders at most) | The visit |
| Each folder that a tab opens (`enter` in `src/tabs.c`) | Now |
| The pinned folders | None (the time of Git decides) |
| The scan (below) | None (the time of Git decides) |

**The scan.** Projects usually lie side by side (`C:\src\a`, `C:\src\b`). A programmer who works in an editor opens only
some of them in Conqueror. So the worker looks one level deep in the parent folders of the known repositories, for
folders that contain a `.git` folder. The limits are 4 parent folders, 400 subfolders in each, local fixed drives only,
and one scan in 10 minutes. A repository that the user removed from the list still gives its parent folder. It never reads a drive from its root to its leaves, and it starts no process. A full scan of
the drives is not necessary for "used last", and it would cost minutes of disk work.

## 4. The model (`src/repos.c`, `src/repos.h`)

No Bare and no Windows headers. The UI thread asks, and two worker threads do all reads of the disk.

- **Near worker**: folders on local drives. It finds roots, reads `HEAD`, scans, and runs `git status` for the rows that
  the UI shows.
- **Far worker**: folders on network drives. It finds roots and reads `HEAD`. It starts only when there is such a
  folder. It runs no `git status`, because that can read thousands of files over the network. A slow server stops only
  this thread. At the end of the app, `repos_quit` waits for it for a short time and then leaves it.
- `repos_rows` gives the UI a copy that changes only when the revision changes. It waits for nothing but the lock, and no
  worker holds the lock during a read.

A row shows only after its first check in this run, so a repository that was deleted yesterday never shows. The check
has three results:

| Result | What occurs |
|---|---|
| `.git` is there | The row shows |
| `.git` is not there, and the folder above it can be read | The repository was deleted or moved. The row does not show. The saved visit stays, so the row returns if the folder comes back |
| The drive is not there, or the server does not answer | The row does not show. The saved visit stays, for the time when the drive comes back |

**When the worker reads.** When Home opens (at most once in 3 seconds), and once in 30 seconds while Home draws frames.
An idle window draws no frames, so it costs nothing. `git status` of one repository runs again at the earliest after 20
times the length of its last run. A large repository then uses at most 5% of one core.

**Saved state**: migration 16.

```sql
CREATE TABLE repositories (
  norm       TEXT PRIMARY KEY,   -- the root in lower case
  root       TEXT NOT NULL,
  used_at    INTEGER NOT NULL,   -- ms since 1970, 0: never opened in Conqueror
  removed_at INTEGER NOT NULL    -- ms since 1970, 0: not removed
) WITHOUT ROWID;
```

A row is hidden when `removed_at` is not 0 and `used_at` is not later. The table keeps the 100 newest rows.

## 5. The UI (`src/ui_repos.c`, `src/ui_repos.h`)

One function, `ui_repos_home(t, w)`, draws the block for all looks. `ui_home` and `ui_places` each have one call.
"Git timeline" opens the folder and then the large view, when the log of the repository is ready.

## 6. Linux and macOS

The model and the UI use only `plat_*` calls, so the Linux version gets the block. The macOS preview has a different UI and
does not get it. The command is not in its table.

## 7. Tests

`tests/test_repos.c`, with disposable folders under %TEMP%: the text of `HEAD` and of a `.git` file, the order of rows,
the visit, the scan and its limits, a removed row and its return, a deleted repository, a drive that is not there, the
saved table, and a change mark from a real `git.exe` (skipped without it).

By hand: captures of Home in Liquid, Normal and Nexus, with an empty list and a full list.
