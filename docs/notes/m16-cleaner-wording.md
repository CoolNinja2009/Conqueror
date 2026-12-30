# Clean screen wording (milestone 16)

Use these strings in Liquid, Normal and Nexus. Replace `{count}`, `{size}`, `{name}`, `{app}`, `{folder}`, `{done}`
and `{code}` with the displayed value. Use sentence case. Use each string exactly as it is written. The plan is
`docs/plans/m16-clean-screen.md`.

The rules for all areas are in `docs/notes/product-voice.md`.

An item is "cleaned" when it is in the Recycle Bin or when it is deleted permanently. The screen says "deleted
permanently" only for the items of `--delete-safe` and `--delete-made` (2026-12-26).

## The screen

| Where | Text |
| --- | --- |
| Command label | Clean |
| Command help | Finds caches, build output and old files that you can move to the Recycle Bin. |
| Right-click menu of a folder and of the folder background | Find space to clean here |
| Home, a fixed or removable drive that is 85% full or more, button | Find space |
| Home, the button, accessible name | Find space to clean on {drive label} |
| Title, scan of the PC | Clean |
| Title, scan of a folder | Clean: {folder} |
| Scan progress | Scanning… {count} folders, {size} |
| Scan progress, button | Cancel |
| Scan cancelled | The scan was stopped. The list is not complete. |
| Summary, with items | {count} items, {size}. {size} is safe to clean. |
| Summary, items that a program uses | {count} items are in use. (They get no mark, so the button has fewer items than the list.) |
| Summary, no item | Nothing to clean here. |
| Some folders not read | {count} folders couldn't be read. |
| Group heading | Safe to clean |
| Group heading | Review first |
| Group help, Safe to clean | Apps make these items again when they need them. |
| Group help, Review first | Old or leftover items. Check each one before you clean it. |
| Row, in use | In use by {app} |
| Row, in use, tip | Close {app}, then scan again. |
| Row, shared files, tip | Other folders also use {size} of these files, so that space isn't freed. |
| Recycle Bin line | Cleaned items go to the Recycle Bin. Disk space comes back when you empty it. |
| Recycle Bin line, button | Open Recycle Bin |
| Buttons | Scan again, Kept items, Close |
| Primary button | Clean {count} items ({size}) |
| Primary button, one item | Clean 1 item ({size}) |
| Primary button, nothing marked | Clean |
| Count in a heading, in the summary and in a sheet | {count} items. A count of 1 gives "1 item", "1 folder" and "1 item is". |
| Folder not found (`:clean {folder}`) | Couldn't find that folder. |
| Details strip, file count | {count} files. A count of 1 gives "1 file". |
| Details strip, rule | Rule: {rule} |
| Details strip, in use | In use by {app}. Close {app}, then scan again. |
| Title, scan of a folder | Clean: {name of the last part of the folder}. The full path is the accessible name. |
| Hover on a row, the tip shows in the second line | The row button tips, "Close {app}, then scan again." or the shared files tip |
| Row menu or row buttons | Show in folder, Keep, Always keep |
| Row button tips | Show in folder. Keep: hide it until the next scan. Always keep: never offer it again. |
| Keep, toast | Kept "{name}". It can show again after the next scan. |
| Always keep, toast | "{name}" is on your Always keep list. |
| Footer, marked items | Frees {size} on {drive} ({free} free now), {size} on {drive} after you empty the Recycle Bin. A network path gives "network folders" and no free space. |
| Space bar legend | {heading} {size}, and "{heading} (review)" for a heading of Review first. The rest: Other {size}. A click goes to the heading. |
| Level help, a deeper level adds space | {help line} {level} adds {size} ({key}). |
| Title bar button | History (key H) |
| Empty list, search | No items match the search. |
| Empty list, level | Nothing at this level. Choose a deeper level. |
| Row mark of a heavy item | Extreme |

## Levels

The level bar is at the top of the screen. Each level also shows the items of the levels before it. Each part
shows the size of its items. The keys 1 to 5 choose a level. Conqueror keeps the level, the order and the headings.

| Level | Help line |
| --- | --- |
| Surface | Caches that apps rebuild on their own. |
| Mid-level | Also package caches, old installers and crash dumps. |
| Deep | Also the build output and the dependencies of projects. |
| Extreme | Also virtual environments, AI models, and old or leftover items. |
| All | Everything the scan found. |

- A level marks all that it shows, also the items of "Review first". So the primary button gives the size of the level.
  An item that a program uses gets no mark. The first level is Surface, until the user chooses one.
- While items of "Review first" have marks, the help line adds, with a warning icon: The items under "Review first" are
  marked too, so check them before you clean.
- A level hides items. A hidden item loses its mark, and a clean never moves it. When a level shows an item again,
  it gets its first mark again. An item that stays in the list keeps the mark that the user gave or removed. A click on
  the level that is on gives all its marks again. "Mark only the safe items" (Select) removes the review items.
- A rule (`:clean safe`, `:clean auto`) moves only the safe items of its level, never an item of "Review first".
- The level of an item comes from Ravager (`level`). When a line has none: shader and appcache are Surface,
  pkgcache and leftover are Mid-level, build is Deep, ai, orphan, stale and Python environments are Extreme.

## The view bar

| Where | Text |
| --- | --- |
| Search field, placeholder | Search the list (Ctrl+F) |
| Search field, clear button tip | Clear the search |
| Sort button | Sort: {Size, Name, Oldest first, App} |
| Group by button | Group by: {Category, App, Drive, Project, Level} |
| Filter button, no filter | Filter |
| Filter button, with filters | {size}, {age}, {category} |
| Marks button | Select |
| Group by Drive, a network path | Network |
| Group by Project, an item with no project | No project |
| Group by App, an item with no app | Other |

## The filter (2026-12-30)

| Where | Text |
| --- | --- |
| Smallest size | Any size, 10 MB or more, 100 MB or more, 1 GB or more |
| Age | Any age, Not used for 30 days, Not used for 90 days, Not used for 180 days, Not used for a year |
| Category | All categories, and the categories of the list |
| Last row | Clear the filter |
| Empty list | No items match the filter. Or: No items match the search and the filter. Button: Clear the filter |

A filter hides items, and a clean never moves a hidden item. An item with no known age never matches an age. Conqueror does not save the filter.

## The report (2026-12-30)

| Where | Text |
| --- | --- |
| Rows of the menus | Save the list as CSV…, Save the list as JSON… |
| Command `:clean report [csv or json] [folder]` | Save the Clean list |
| Its help | Saves the items that Clean shows as a file (csv or json) in a folder. Without a folder, asks for it. |
| File name | Clean report.csv, then Clean report (2).csv. It never replaces a file. |

## The pages Windows, Apps and Startup (2026-12-30, Windows only)

| Where | Text |
| --- | --- |
| Page bar | Files, Windows, Apps, Startup |
| Windows, top | Only the tools of Windows delete these items, with administrator rights. They don't go to the Recycle Bin, so this can't be undone. |
| Its button | Check, Checking, Check again |
| State of an item | Not checked, Nothing to delete, {size}, Up to {size} (components), Windows is deleting it: {n}%, Deleted. Free space grew by {size}. Restart the PC to finish. |
| Items | Previous version of Windows, Delivery Optimization files, Old versions of Windows components, Windows Update downloads |
| Delete sheet | Delete "{item}"? {warning} Windows runs: {tool}. Buttons: Cancel (primary), Delete permanently |
| Windows Update downloads | Windows has no tool that deletes only these. The storage settings of Windows can clean old updates and temporary files. Button: Open Storage Sense |
| Heading | Virtual disks of WSL and Docker. Buttons: Show in folder, Instructions |
| Apps, top | {count} apps, {size}. Search the apps (Ctrl+F). Sort: Size, Name, Longest unused |
| Apps, last use | Used today, Used {n} days ago, Used {n} months ago, Last use not known |
| Uninstall sheet | Uninstall {app}? This opens the uninstaller of the app, and it decides what it removes. Buttons: Cancel, Open the uninstaller |
| Sheet after it | {app} is uninstalled. Clean can look for folders that it left. Buttons: Not now, Find what it left |
| Bar of that scan | Folders that {app} left. Check each one before you clean. Button: Show everything |
| Startup, place | Registry, only for you. Registry, for all users. Startup folder, only for you. Startup folder, for all users |
| Startup, button | Open Startup settings |

The text of each warning is in `src/winclean.c`. The words "can't be undone" must stay in it (`tests/test_winclean.c`).

The search finds a part of the name, the folder, the app, the rule, the reason or the category, with no case.

## The menus

| Menu | Items |
| --- | --- |
| Item (right-click, Shift+F10, Menu key) | Mark or Unmark, Why is it here?, Show in folder, Open in a new tab, Open the project folder, Copy path, Copy details, Mark all of {app}, Unmark all of {app}, Mark all of this project, Unmark all of this project, Scan the folder above it, Show the space inside, Open a terminal here, Keep until the next scan, Always keep |
| Heading | Mark all here, Unmark all here, Collapse or Expand, Expand all, Collapse all, Open the folder (Group by Project) |
| Group heading | Mark all here, Unmark all here, Collapse or Expand |
| Select button | Mark all (Ctrl+A), Unmark all (Ctrl+Shift+A), Invert the marks (Ctrl+I), Mark only the safe items, Mark the items not used for 30 days, … for 90 days, … for 180 days, Copy the list |
| List background | Scan again, the items of Select, Expand all, Collapse all, Copy the list, History, Kept items, Open Recycle Bin |

| Where | Text |
| --- | --- |
| Marks, toast | {what}: {count} items changed. |
| Marks, no change | No marks changed. |
| Copy path, toast | Path copied |
| Copy details, toast | Details copied |
| Copy the list, toast | Copied the list ({count} items). |
| Busy, toast | Wait until the current scan or cleanup finishes. |
| Open, the folder is gone | That folder is gone. |

## Settings > Clean

| Where | Text |
| --- | --- |
| Page | Clean |
| Level, title | Level |
| Level, help | Surface shows caches, Deep adds build output, and Extreme adds virtual environments. |
| Switch | Find space on full drives |
| Switch, help | Home shows a Find space button on a drive that is 85% full or more. |
| Row | Clean. Find caches, build output and old files that you can move to the Recycle Bin. Button: Open |
| Row | Cleanup history. {count} cleanups, {size} cleaned. Or: No cleanups yet. Button: Clear |

## Clean this every week

The list menu has "Clean this every week". It writes a rule file `clean-weekly.yaml` (`clean-weekly-2.yaml` and so on) in the rules folder.
The rule runs `:clean auto <level> <folder>` each Sunday at 10:00. The rule gets a dry run before its first run.

| Where | Text |
| --- | --- |
| List menu | Clean this every week |
| Rule name | Clean {folder name} every week |
| Toast | Created the rule {file}, which cleans every Sunday at 10:00. Enter :rules show to change it. |
| Toast, no free name | Couldn't find a free name in the rules folder. |

## History

Conqueror keeps the last 100 cleans and the totals in state.db. Undo adds a line, but it does not change the totals.
A record of an older version does not know which items were deleted permanently. It keeps the text "Moved".

| Where | Text |
| --- | --- |
| Title | History |
| Totals | Moved {count} items ({size}) to the Recycle Bin in {count} cleanups. Undo doesn't change this total. |
| No clean | No cleanups yet. |
| Totals, all permanent | Deleted {count} items permanently ({size}) in {count} cleanups. Undo doesn't change this total. |
| Totals, both | Moved {count} items to the Recycle Bin and deleted {count} permanently ({size}) in {count} cleanups. Undo doesn't change this total. |
| Row, a clean | Moved {count} items ({size}) |
| Row, all permanent | Deleted {count} items permanently ({size}) |
| Row, both | Moved {count} items to the Recycle Bin and deleted {count} permanently ({size}) |
| Row, an Undo | Restored {count} items |
| Row, second line | Clean screen, Rule or Undo. {folder}, or This PC |
| Buttons | Clear history, Close |
| Clear, toast | Cleanup history cleared. |

## The sheet "Why is it here?"

Open it from the item menu or with I. It shows the name, the path, the reason of Ravager, the size and group, the
level and category, the app and rule, the project, and the reasons as sentences. Its buttons are Show in folder,
Keep, Always keep and Close.

| Reason code | Text |
| --- | --- |
| detector | A built-in check found it. |
| regenerable | An app can rebuild it. |
| project:{kind} | It is in a {kind} project. |
| marker:{file} | The project has {file}. |
| proof:{file} | The folder above has {file}, so it is build output. |
| age_days:{n} | Not changed for {n} days. |
| bulk_access | A tool, not a person, read its files all at once. |
| git_untracked | Git doesn't track it. |
| last_access | Its age is based on when its files were last opened. |
| feedback | Your earlier choices changed its place in the list. |
| model:{feature}:{+ or -} | The ranker: {it looks like build output, a cache, settings, your work} ({for or against} a clean). |
| other codes | The code as it is |

## Keys

| Key | Action |
| --- | --- |
| Esc | Close the screen (a sheet or a menu first) |
| F5 | Scan again |
| Ctrl+F | Go to the search field |
| 1 to 5 | Surface, Mid-level, Deep, Extreme, All |
| Up, Down, Home, End, Page Up, Page Down | Move the selection |
| Space | Mark or unmark the selected item |
| Enter, double-click | Show the selected item in its folder |
| I | Why is it here? |
| H | History |
| K, Shift+K | Keep, Always keep |
| Ctrl+C | Copy the path |
| Ctrl+A, Ctrl+Shift+A, Ctrl+I | Mark all, unmark all, invert the marks |
| Shift+F10, Menu key | The item menu |

## The commands of the levels

| Command | Label | Help |
| --- | --- | --- |
| `:clean surface [folder]` | Clean: Surface (caches) | Opens Clean at the Surface level, with caches that apps rebuild on their own. |
| `:clean mid [folder]` | Clean: Mid-level | Opens Clean at the Mid-level, which adds package caches, old installers and crash dumps. |
| `:clean deep [folder]` | Clean: Deep (build output) | Opens Clean at the Deep level, which adds build output and project dependencies. |
| `:clean extreme [folder]` | Clean: Extreme (virtual environments) | Opens Clean at the Extreme level, which adds virtual environments, AI models, and old or leftover items. |
| `:clean all [folder]` | Clean: All | Opens Clean with every item the scan finds. |

## The clean of a rule (`:clean safe [folder]`, `:clean auto <level> [folder]`)

A rule can clean with no screen. It moves only the safe items that no program uses. The toasts of a clean with Undo
are the same as for the screen, except the rows below.

| Where | Text |
| --- | --- |
| Command label | Clean the safe items |
| Command help | Moves safe items that no app is using to the Recycle Bin, without a list. For rules. Undo puts them back. |
| Rule dry run, a folder | Move the safe items in {folder} to the Recycle Bin |
| Rule dry run, the PC | Move the safe items of this PC to the Recycle Bin |
| `clean auto`, label | Clean the safe items of a level |
| `clean auto`, help | Moves the safe items of a level (surface, mid, deep, extreme or all) that no app is using to the Recycle Bin, without a list. For rules. Undo puts them back. |
| `clean auto`, dry run, a folder | Move the safe items of the level {level} in {folder} to the Recycle Bin |
| `clean auto`, dry run, the PC | Move the safe items of the level {level} on this PC to the Recycle Bin |
| Nothing found, toast | The rule found nothing to clean. |
| No item cleaned, toast | The rule didn't clean anything. Open Clean to see why. |
| Some items stay, toast | Moved {done} of {count} items ({size}) to the Recycle Bin. The other {count} stayed. |
| Failed, toast | The rule didn't run. {the text of the failure} |
| Busy, rule log and toast | A scan or a cleanup is running, so the rule didn't run. |
| Screen open, rule log and toast | The Clean screen is open. Close it, then run the rule again. |
| `:clean` during a rule clean | A rule is cleaning. Wait until it finishes. |

## Categories

Ravager gives the category as a code. Show these names. Show an unknown code as it is.

| Code | Text |
| --- | --- |
| shader | Shader caches |
| appcache | App caches |
| pkgcache | Package manager caches |
| build | Build output |
| ai | AI tools |
| leftover | Old installers and crash dumps |
| orphan | Left by removed apps |
| stale | Not used for a long time |
| empty | Empty folders |
| shortcut | Broken shortcuts |
| unknown | Other items |

These are the category codes of the rule pack `2026.12.6` (`ravager rules --json`).

## The confirmation sheet

| Where | Text |
| --- | --- |
| Dry run in progress | Checking {count} items… |
| Dry run in progress, second line | {time left}, for example: A few seconds left |
| Title | Move to Recycle Bin? |
| Title, some items go permanently or the bin is full | Clean these items? |
| Title, nothing can move | Nothing can be cleaned |
| Body | {count} items, {size}, will move to the Recycle Bin. You can undo this. |
| Body, with items of Review first (warning colour) | {count} items, {size}, are from "Review first". Check them before you clean. One item: {count} item, {size}, is from "Review first". Check it before you clean. |
| Body, with kept items | {count} items, {size}, will move to the Recycle Bin. {count} items will stay. |
| Body, items that go permanently | {count} items, {size}, will be deleted permanently. Apps make them again when they need them. One item: An app makes it again when it needs it. |
| Body, the other items | {count} items, {size}, will move to the Recycle Bin. You can undo that part. |
| Body, items in the bin | The space comes back when you empty the Recycle Bin. |
| Body, full bin (warning colour) | {count} items, {size}, need space in the Recycle Bin of {drives}, and it is full. "Empty and clean" first deletes all that is in it. You can't undo that. |
| Choice (Windows; also in Settings > Clean) | Delete permanently: Nothing, Safe items, All that apps make again |
| Button, full bin | Empty and clean |
| Sheet, work | Emptying the Recycle Bin… Closing the apps… Button: Cancel |
| Body, with long paths | {count} folders have very long paths. Conqueror packs them before the move and unpacks them when you undo. |
| Body, with one long path | 1 folder has a very long path. Conqueror packs it before the move and unpacks it when you undo. |
| Sheet, while the dry run is stopped | Cancel |
| List heading | Will move |
| List heading | Will stay |
| Buttons | Move, Cancel |
| Buttons, nothing can move | Close |

## The clean

| Where | Text |
| --- | --- |
| Progress | Cleaning… {done} of {count}. {time left} |
| Progress, button | Stop |
| After Stop | Stopping after the items in work… |
| Toast, all cleaned | Moved {count} items ({size}) to the Recycle Bin. |
| Toast, items went permanently | Deleted {count} items permanently ({size}). With both: Moved {count} items to the Recycle Bin and deleted {count} permanently ({size}). One item: Deleted "{name}" permanently ({size}). Then one of: The list shows the {count} that stayed. {size} stayed, because apps use it now. Undo can restore {count} of them. |
| Toast, one item | Moved "{name}" ({size}) to the Recycle Bin. |
| Toast, some kept | Moved {done} of {count} items to the Recycle Bin. The list shows the other {count}. |
| Toast, none cleaned | Nothing was cleaned. The list shows why. |
| Toast, Undo cannot restore all | Moved {count} items ({size}) to the Recycle Bin. Undo can restore {done} of them. |
| Toast, the program stopped in the clean | Clean stopped unexpectedly. Items moved to the Recycle Bin: {done}. |
| Toast button | Undo |
| Sheet title, run stopped | Cleanup stopped |
| Sheet body, run stopped | The cleanup stopped because a check after a move failed. {done} items are in the Recycle Bin. All permanent: {done} items were deleted permanently. Both: {count} items are in the Recycle Bin, and {count} were deleted permanently. |
| Sheet body, detail | "{name}": {text} |
| Sheet buttons, run stopped | Open Recycle Bin, Close |
| After Undo, unpack failed | "{name}" is back, but some files with very long paths are still packed inside it. |

## Kept items

| Where | Text |
| --- | --- |
| Sheet title | Kept items |
| Sheet help | Clean never offers these items or anything in them. |
| Empty | The list is empty. |
| Row button | Remove |
| Removed, toast | Removed "{name}" from the list. Scan again to see it. |
| Buttons | Close |

## Problems

| Where | Text |
| --- | --- |
| Program not found | Clean isn't installed. Install Conqueror again. |
| Different version | Clean doesn't match this version of Conqueror. Update Conqueror. |
| Program failed | Clean couldn't finish. {text} |
| Other work in progress | Wait until the current scan or cleanup finishes. |

## Why an item stays

Ravager gives a code. Show the text of its row. Put the detail of Ravager (`error`) after the text when there is
one. For a code that is not in the table, show: It couldn't be cleaned ({code}).

| Code | Text |
| --- | --- |
| `missing` | It's gone. |
| `blocked` | {app} is using it. Close {app}, then scan again. |
| `in_use` | An app is using a file in it. |
| `cancelled` | You stopped the cleanup. |
| `inside_other` | It is in another item of this list. |
| `id_mismatch`, `not_candidate`, `rule_changed`, `group_changed`, `kind_changed`, `review_needs_flag`, `no_rule`, `empty`, `too_small`, `no_proof`, `rule_inside`, `no_evidence`, `system_folder` | It changed after the scan. Scan again. |
| `too_new` | It was used recently. |
| `not_empty` | It isn't empty. |
| `target_exists` | Its target is back. |
| `drive_missing` | The drive of its target isn't connected. |
| `app_installed` | Its app is installed. |
| `online_only` | It has online-only files. |
| `reparse` | It is a link, or a folder above it is a link. |
| `mount` | A drive is mounted in it. |
| `excluded` | It is on your Always keep list. |
| `contains_excluded` | It holds an item on your Always keep list. |
| `user_work`, `contains_protected` | It holds your files. |
| `secret`, `contains_secret` | It holds keys or passwords. |
| `git` | It holds tracked files of a Git repository. |
| `game_save` | It holds game saves. |
| `vm_disk` | It holds a virtual machine disk. |
| `ai_config` | It holds settings of an AI tool. |
| `root`, `system`, `own_data` | It is a system folder. |
| `not_fixed_drive` | It isn't on a fixed drive of this PC. |
| `no_recycle_bin` | The Recycle Bin is off for this drive. |
| `too_large_for_bin` | It is larger than the Recycle Bin of this drive. |
| `bin_full` | The Recycle Bin of this drive is full. |
| `no_delete` | W_OS " couldn't delete it. |
| `bin_unknown` | Couldn't read the size of the Recycle Bin on this drive. |
| `permanent_delete`, `unexpected_item` | Windows didn't let it go to the Recycle Bin. |
| `path_too_long` | Its path is too long for the Recycle Bin. |
| `no_hold_link` | This drive can't protect the file during the move. |
| `move_failed` | Windows couldn't move it. |
| `after_check`, `partial_move` | A check after the move failed. |

## Close the apps that use items (2026-12-26)

| Where | Text |
| --- | --- |
| Status line, button | Close the apps… |
| Sheet title | Close these apps? |
| Sheet body | {count} items, {size}, are in use by the apps below. |
| Sheet warning | Save your work first. An app can ask you to save, and then it stays open until you answer. |
| Sheet buttons | Close and scan again, Cancel |
| Toast, some stay | {count} apps are still open, so their items stay. |

## Administrator rights and the Tree map (2026-12-22)

| Where | Words |
|---|---|
| Reason `needs_admin` | Only an administrator can move it. |
| Sheet after the dry run | <n> items, <size>, can move only with administrator rights. Windows asks for your permission. |
| Its buttons | Move as administrator (when all items need it), Move all as administrator |
| Switch on the Tree map | Space to clean |
| Marks on a tile | Safe to clean, Review first |
| Menu of a tile | Open Clean here |
