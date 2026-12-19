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
| Right-click on a mark | Open, Copy hash, Copy message |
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
