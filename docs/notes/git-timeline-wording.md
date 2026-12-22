# Git timeline wording

The UI words of the Git timeline (`src/ui_timeline.c`). The design is
`docs/superpowers/specs/2026-12-19-git-timeline-design.md`. Use these words exactly. Write new words in the same
style: short, plain, sentence case, no "please".

The rules for all areas are in `docs/notes/product-voice.md`.

## The strip

| Place | Words |
|---|---|
| Older arrow (tooltip) | Older commits |
| Newer arrow (tooltip) | Newer commits |
| Expand button (tooltip) | Open the large view |
| Range chip | Past week, Past month, Past 3 months, Past 6 months, Past year, All |
| Range chip after a zoom or a pan | The span in words, for example "2 months", "9 days", "5 hours" |
| Now chip | Now |
| Axis (screen reader name) | Git timeline |
| Empty repository | No commits yet |
| Log error | Git couldn't read the history of this repository. |

## The peek card

| Case | Words |
|---|---|
| One commit | The author, the age ("3 months ago"), the subject, the short hash, "1 file" or "N files", "+N", "−N" |
| A commit that is not pushed | Not pushed |
| A group | N commits here; "and N more"; Click or use the wheel to separate them |
| The Now dot | Now; "Not committed: N modified, N new" or "No uncommitted changes" |

## Menus

| Menu | Items |
|---|---|
| Right-click on a mark | Open, Copy hash, Copy message, Edit message |
| Right-click on the axis | The six ranges, then "Hide the Git timeline" |
| View menu | Git timeline (check), Open the Git timeline |

## Commands, settings and toasts

| Place | Words |
|---|---|
| Command label | Git timeline |
| Command help | Shows or hides the timeline of the commits above the file list. :timeline open opens the large view. |
| Setting | Show the Git timeline in repositories |
| Setting help | A strip of the commits above the file list (Ctrl+Shift+G). |
| Toast: not in a repository | This folder isn't in a Git repository. |
| Toast: no git.exe | Git isn't installed. Conqueror needs git.exe on the search path. |
| Toast: copy | Hash copied; Message copied |

## The large view

| Place | Words |
|---|---|
| Title | Timeline |
| Scope switch | Repository, This folder |
| Author chip (screen reader) | Show only <name> |
| Close button (tooltip) | Close the large view |
| Committer line | Committed by <name>, <age> |
| Hash button (tooltip) | Copy hash |
| Chips | <branch>, <tag>, Merge, Not pushed |
| Move buttons | Older, Newer |
| Work tree | Not committed; "N modified, N new"; Work tree changes compared with HEAD. |
| Files header | 1 file changed, N files changed |
| File states (screen reader) | Added, Modified, Deleted, Renamed, Not tracked, Type changed |
| Diff pane | Show all; Binary file. No text diff.; No changes. |
| Errors | Git couldn't read the message.; Git couldn't read the files.; Git couldn't read this diff. |
| No files | This commit changes no files.; No uncommitted changes. |
| Double-click on a deleted file | This file is no longer on disk. |

## Commit edits

| Place | Words |
|---|---|
| Buttons | Edit message, Edit author, Squash |
| Button help | Change the message of this commit (F2); Change the author name and email of this commit; Squash this commit into the one before it; Only a commit with one parent can be squashed |
| Message field (help) | Put the subject on the first line. Leave one empty line before the details. |
| Squash note | This commit and the commit before it become one commit. |
| Author fields | Name, Email; The date of the commit stays. |
| Form buttons | Cancel, Save (Ctrl+Enter); "Saving…" while it runs |
| Confirm sheet title | Change 1 commit?; Change N commits? |
| Confirm sheet lines | This commit is on <upstream>. Other people may have it. After this change, a push needs force.; <names> keep(s) the old commit.; N commits lose their signature.; The work tree and the staged files don't change. Undo moves the branch back. |
| Confirm sheet buttons | Cancel (the focus), Change |
| Toasts in the large view | Message changed; Author changed; Commits squashed; Change undone (with "Undo" after an edit) |
| Refusals | A rebase (merge, cherry-pick, revert, bisect) is in progress. Finish it or stop it first.; HEAD is detached. Conqueror changes commits only on a branch.; This commit isn't in the history of <branch>.; This commit has no parent commit. There is nothing to squash it into.; A merge commit can't be squashed.; The message is empty.; Enter a name and an email. They can't have <, > or a line break.; Git has no name and email for you. Set user.name and user.email in Git.; Conqueror can change commits only in a SHA-1 repository.; This commit has the text encoding <name>, so its author can't be changed. |
| Errors | The branch moved after the check. Nothing changed.; Git didn't accept the new commits. Nothing changed.; The branch changed after the edit. Conqueror can not undo it. |
