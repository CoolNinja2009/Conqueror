# Git timeline wording

The UI words of the Git timeline (`src/ui_timeline.c`). The design is
`docs/superpowers/specs/2026-12-19-git-timeline-design.md`. Use these words exactly. Write new words in the same
style: short, plain, sentence case, no "please".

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
| Log error | Git could not read the history of this repository. |

## The peek card

| Case | Words |
|---|---|
| One commit | The author, the age ("3 months ago"), the subject, the short hash, "1 file" or "N files", "+N", "−N" |
| A commit that is not pushed | Not pushed |
| A group | N commits here; "and N more"; Click or use the wheel to separate them |
| The Now dot | Now; "Not committed: N modified, N new" or "No changes that are not committed" |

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
| Setting help | A strip of the commits above the file list. Ctrl+Shift+G. |
| Toast: not in a repository | This folder is not in a Git repository. |
| Toast: no git.exe | Git is not installed. Conqueror needs git.exe on the search path. |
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
| Work tree | Not committed; "N modified, N new"; The changes in the work tree, against HEAD. |
| Files header | 1 file changed, N files changed |
| File states (screen reader) | Added, Modified, Deleted, Renamed, Not tracked, Type changed |
| Diff pane | Show all; Binary file. No text diff.; No changes. |
| Errors | Git could not read the message.; Git could not read the files.; Git could not read this diff. |
| No files | This commit changes no files.; No changes that are not committed. |
| Double-click on a deleted file | This file is not on the disk now. |

## Commit edits

| Place | Words |
|---|---|
| Buttons | Edit message, Edit author, Squash |
| Button help | Changes the message of this commit. F2; Changes the author name and e-mail of this commit; Squash into previous: joins this commit and the commit before it; Only a commit with one parent can be squashed |
| Message field (help) | Put the subject on the first line. Leave one empty line before the details. |
| Squash note | This commit and the commit before it become one commit. |
| Author fields | Name, E-mail; The date of the commit stays. |
| Form buttons | Cancel, Save (Ctrl+Enter); "Saving…" while it runs |
| Confirm sheet title | Change 1 commit?; Change N commits? |
| Confirm sheet lines | This commit is on <upstream>. Other people can have it. After this change, a push needs force.; <names> keep(s) the old commit.; N commits lose their signature.; The work tree and the staged files do not change. Undo moves the branch back. |
| Confirm sheet buttons | Cancel (the focus), Change |
| Toasts in the large view | Message changed; Author changed; Commits squashed; Change undone (with "Undo" after an edit) |
| Refusals | A rebase (merge, cherry-pick, revert, bisect) is in progress. Finish it or stop it first.; HEAD is detached. Conqueror changes commits only on a branch.; This commit is not in the history of <branch>.; This commit has no parent commit. There is nothing to squash it into.; Conqueror can not squash a merge commit.; The message is empty.; Type a name and an e-mail. They can not have <, > or a line break.; Git has no name and e-mail for you. Set user.name and user.email in Git.; Conqueror can change commits only in a SHA-1 repository.; This commit has the text encoding <name>. Conqueror can not change its author. |
| Errors | The branch moved after the check. Nothing changed.; Git did not accept the new commits. Nothing changed.; The branch changed after the edit. Conqueror can not undo it. |
