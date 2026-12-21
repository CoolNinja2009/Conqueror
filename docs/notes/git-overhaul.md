# Native Git work

- [x] Inspect the existing Git workers, timeline, status, diff and edit paths.
- [ ] Protect edits and recovery. Extend the worker queues and cancellation.
- [ ] Extend file status and explorer actions.
- [x] Extend the graph, selection and search.
- [ ] Add read-only history tabs and lazy access to Git objects.
- [x] Add a preview and more history edits.
- [x] Extend diff and merge tools.
- [x] Add branch, stash, remote, worktree and submodule actions.
- [ ] Add repository maintenance actions.
- [x] Add repository summaries and local change analysis.
- [x] Add optional hosting services.
- [ ] Test each phase and measure small and large repositories.

The status worker watches folders. The log worker serves one active timeline and its diff queries.
The editor starts a separate job. The workers do not share a queue for each repository.
The timeline reads a bounded log from HEAD, local branches, remote-tracking branches and tags.
The timeline snapshot reads Git objects. Open at commit still uses a separate temporary clone.
The edit model and object writer assume SHA-1.

## First changes

- [x] Save the old tip, check the current tip, move the branch and expire the oldest numbered Undo ref in one Git transaction.
- [x] Refuse Undo after a branch switch. Test a locked recovery ref and a concurrent branch change.
- [x] Check remote-tracking refs before an edit. Check the first matching remote name again before the transaction.
- [x] Count changes on the worker. Reuse folder prefixes and cache the strongest state of the root.
- [x] Show staged, unstaged, untracked and conflict counts in Now. A file can have both staged and unstaged changes.
- [x] Search loaded commits with Ctrl+F and Enter. Match the subject, author name, email, hash, tag or local author date (YYYY-MM-DD).
- [x] Compare commits with Shift+Left or Shift+Right. Keep the first selection as the base. A plain arrow returns to single selection.
- [x] Use both commit IDs for the file list, patch and cache key. Declare only visible file rows.

## Graph, snapshots and history edits

- [x] Keep the graph in Git date order and the time scale in author date order. Draw visible graph rows only.
- [x] Use Ctrl+G in the large view. Select a row, compare with Shift, or use the context menu to show ancestors.
- [x] Use Ctrl+B to browse a snapshot. Read each tree and blob by ID. Never follow a historical link.
- [x] Use Ctrl+P to search paths below the current folder. Enter opens a folder. Backspace returns to its parent.
- [x] Keep the file path when the selected commit changes. Indicate an absent path. Compare a file with HEAD.
- [x] Filter the timeline by file with Git log --follow. Clear the filter with the close button in the header.
- [x] Show text, a bounded PNG preview or a hex preview. Save a regular blob to an unused name with ops_new_data.
- [x] Show split and unified diffs, word changes and whitespace controls. Move between hunks.
- [x] Create local branches and lightweight tags. Check the name and require an absent ref. Do not switch branches.
- [x] Accept an optional UTC author date. Preview exact commit and tip hashes, then verify them before the write.
- [x] Add Ctrl+Y and Ctrl+Shift+Z for session Redo. Refuse Undo and Redo on a different branch or a known published tip.

## Measurements on Windows, Release

The Git command times include process startup and stdout capture. Each value is the median of five runs after one warm-up.
Both disposable repositories came from tools/make_git_fixture.ps1 and had five changes.

| Commits | Porcelain v2 status | Graph log across refs |
| --- | ---: | ---: |
| 100 | 33.72 ms | 34.52 ms |
| 5,000 | 40.93 ms | 80.90 ms |

In test_git, 100 synthetic status records took 0.015 ms to parse. 100,000 took 30.517 ms.
The 100,000 root lookups took 0.286 ms and 0.339 ms respectively in that run.
One four-commit check and rewrite in test_gitedit took 735 ms.
These times do not measure live frame rate or performance with millions of objects.

## Git tools

Open the large timeline, select a commit, then choose Tools or press Ctrl+T. The dashboard reads
short status, contributions by author across refs and file change totals for the last twelve commits.
Choose an action in the left column. Reload reads the current inputs. Review locks the form until
Cancel or confirmation. Only confirmation starts a write.

### History

- Rebase starts with the selected commit and ends at HEAD. Select a linear range that starts after
  the root. Move whole lines, keep pick or change it to drop. The text after the full hash identifies
  the commit and does not change its subject. Optionally specify a different base revision.
- Split commit puts the content change of one existing file in a first commit and the remaining
  changes in a second. Select a commit that modified more than one file.
- Edit file opens the selected regular file. Use a repository-relative path with forward slashes.
  The resulting branch ends at the edited commit.
- Cherry-pick and Revert apply a single-parent change or its inverse on HEAD. Replays use Git
  merge-tree with an explicit base. Conflicts stop publication. Resolve existing checkout conflicts
  separately in Merge editor.
- New branch remains the default. Current branch requires a clean checkout, including no untracked files.
  It saves the previous tip in Recovery, updates the index and working tree and moves the checked branch
  with an expected old hash. Edit and Split replay subsequent linear commits in this mode. Conflicts stop
  the replay. Rebuilt commits lose signatures. These actions require a Git identity and SHA-1 objects.
  Avoid concurrent checkouts. Updating files and moving the ref are separate Git operations. If interrupted,
  check status and Recovery before continuing.

### Index and recovery

- Stage lines and Unstage lines take a tracked file and a change number. Reload after each change.
  The worker checks the displayed comparison and index bytes again before applying a line.
  Both an added line and a removed line in a replacement have their own number.
- Merge editor reads the common base, ours and theirs from the three unmerged stages. Select a version
  as a starting point and edit the result. Apply checks for changes since loading, saves the old
  working file in a recovery commit, stages the result and checks it out. A failed checkout can leave
  the result staged. All three entries must be regular files with the same mode.
- Edit file, Rebase and Merge editor keep edited text in the local settings database. Reopen the same
  tool and source to recover a matching draft. Discard draft or finish the action to clear it.
  The settings writer runs asynchronously. The last keystrokes can be lost on a sudden exit.
- Recovery lists saved undo refs and persistent checkpoints. Copy a ref into the first field and
  supply a fresh branch name. Existing history edits retain up to 20 numbered undo refs.
  Before line edits the worker saves the index as a commit. Stash save and apply checkpoint tracked
  changes when present. Checkpoints remain under refs/conqueror/checkpoints and the list shows up to
  120 recent entries. This does not journal arbitrary filesystem changes, untracked files or remote actions.

### Repository and hosting

- Remotes lists names. Enter a name and an HTTPS URL to add one, or enter fetch or remove.
- Stashes accepts save with a message or apply with a stash ID. Applying keeps the stash.
- Worktrees accepts add, lock, unlock and remove. Add creates a detached checkout at HEAD.
  Remove uses Git's normal checks and deletes the clean checkout.
- Submodules accepts sync and update for a path. Update initializes and checks out the recorded revision.
- Hosting takes a remote name and GitHub, GitLab or Forgejo. Reload after changing either.
  The links use HTTPS and accept simple HTTPS and git@host:path remotes. Enter a review number
  to fetch the pull or merge request head into a new review/<provider>-<number> branch.
  Git uses the local credential configuration. No token is stored by the panel. Server-side issue
  editing and review submission are outside these controls.

### Explorer and limits

The top Older and Newer buttons request 5,000 commits per page with a one-record lookahead.
Each page has a 64 MiB limit and search sees the current page. Changing refs may shift page boundaries.
The graph draws up to 16 lanes. An ellipsis indicates a missing edge. Search does not read commit bodies.
File history can follow renames. Snapshot navigation retains the literal path.
The file list query allows 8 MiB, the patch 32 MiB and snapshot trees 16 MiB.
The snapshot viewer allows 8 MiB per blob. PNG, JPEG, BMP and GIF previews allow four million pixels
and at most 4096 pixels per dimension. Play uses a temporary file and Bare codecs for MP4, MOV, WMV,
MP3, WAV, FLAC and M4A. A crash can leave a temporary file behind. Hex shows the first 4096 bytes.
Save a copy allows 64 MiB and writes raw Git bytes, including LFS pointers. Open at commit creates
a separate, writable temporary shallow clone in a new Explorer tab. The in-timeline browser is read-only.

The Git tools panel allows 2 MiB per text input, merge side, rebase plan or numbered comparison.
Tree rebuilding allows 16 MiB per directory listing. Larger Git inputs use a temporary delete-on-close file.
Line edits require newline-terminated text. Index updates cannot lock out an external edit between
verification and the Git write. Remote tracking refs may be stale. The Git runner disables hooks
and fsmonitor. Network and checkout operations can invoke Git helpers and repository filters.
Use repositories you trust. The tools do not provide a shared operation queue across applications.
