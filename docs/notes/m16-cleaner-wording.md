# Clean screen wording (milestone 16)

Use these strings in Liquid, Normal and Nexus. Replace `{count}`, `{size}`, `{name}`, `{app}`, `{folder}`, `{done}`
and `{code}` with the displayed value. Use sentence case. Use each string exactly as it is written. The plan is
`docs/plans/m16-clean-screen.md`.

The screen never says "delete". An item is "cleaned" when it is in the Recycle Bin.

## The screen

| Where | Text |
| --- | --- |
| Command label | Clean |
| Command help | Find caches, build output and old files that you can move to the Recycle Bin. |
| Right-click menu of a folder and of the folder background | Find space to clean here |
| Title, scan of the PC | Clean |
| Title, scan of a folder | Clean: {folder} |
| Scan progress | Scanning… {count} folders, {size} |
| Scan progress, button | Cancel |
| Scan cancelled | The scan was stopped. The list is not complete. |
| Summary, with items | {count} items, {size}. {size} is safe to clean. |
| Summary, no item | Nothing to clean here. |
| Some folders not read | {count} folders could not be read. |
| Group heading | Safe to clean |
| Group heading | Review first |
| Group help, Safe to clean | Apps make these items again when they need them. |
| Group help, Review first | Old or left items. Look at each one before you clean it. |
| Row, in use | In use by {app} |
| Row, in use, tip | Close {app}, then scan again. |
| Row, shared files, tip | Other folders also use {size} of these files. That space stays. |
| Recycle Bin line | Cleaned items go to the Recycle Bin. Disk space comes back when you empty it. |
| Recycle Bin line, button | Open Recycle Bin |
| Buttons | Scan again, Kept items, Close |
| Primary button | Clean {count} items ({size}) |
| Primary button, one item | Clean 1 item ({size}) |
| Primary button, nothing marked | Clean |
| Count in a heading, in the summary and in a sheet | {count} items. A count of 1 gives "1 item", "1 folder" and "1 item is". |
| Folder not found (`:clean {folder}`) | There is no folder with this path. |
| Details strip, file count | {count} files. A count of 1 gives "1 file". |
| Details strip, rule | Rule: {rule} |
| Details strip, in use | In use by {app}. Close {app}, then scan again. |
| Title, scan of a folder | Clean: {name of the last part of the folder}. The full path is the accessible name. |
| Hover on a row, the tip shows in the second line | The row button tips, "Close {app}, then scan again." or the shared files tip |
| Row menu or row buttons | Show in folder, Keep, Always keep |
| Row button tips | Show in folder. Keep: hide it until the next scan. Always keep: never offer it again. |
| Keep, toast | Kept "{name}". It can show again after the next scan. |
| Always keep, toast | "{name}" is on your Always keep list. |

## The clean of a rule (`:clean safe [folder]`)

A rule can clean with no screen. It moves only the safe items that no program uses. The toasts of a clean with Undo
are the same as for the screen, except the rows below.

| Where | Text |
| --- | --- |
| Command label | Clean the safe items |
| Command help | Moves the safe items that no program uses to the Recycle Bin, with no list. For a rule. Undo puts them back. |
| Rule dry run, a folder | Move the safe items in {folder} to the Recycle Bin |
| Rule dry run, the PC | Move the safe items of this PC to the Recycle Bin |
| Nothing found, toast | The rule found nothing to clean. |
| No item cleaned, toast | The rule cleaned no item. Open Clean to see the reasons. |
| Some items stay, toast | Moved {done} of {count} items ({size}) to the Recycle Bin. {count} items stay. |
| Failed, toast | The rule did not clean. {the text of the failure} |
| Busy, rule log and toast | A scan or a clean works now. The rule did not clean. |
| Screen open, rule log and toast | The Clean screen is open. Close it, then run the rule again. |
| `:clean` during a rule clean | A rule cleans now. Wait until it is complete. |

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
| unknown | Other items |

These are the category codes of the rule pack `2026.12.6` (`ravager rules --json`).

## The confirmation sheet

| Where | Text |
| --- | --- |
| Dry run in progress | Checking {count} items… |
| Title | Move to Recycle Bin? |
| Title, nothing can move | Nothing can be cleaned now |
| Body | {count} items, {size}, will move to the Recycle Bin. You can undo this. |
| Body, with kept items | {count} items, {size}, will move to the Recycle Bin. {count} items will stay. |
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
| Progress | Cleaning… {done} of {count} |
| Progress, button | Stop |
| After Stop | Stopping after this item… |
| Toast, all cleaned | Moved {count} items ({size}) to the Recycle Bin. |
| Toast, one item | Moved "{name}" ({size}) to the Recycle Bin. |
| Toast, some kept | Moved {done} of {count} items to the Recycle Bin. {count} items stay: see the list. |
| Toast, none cleaned | No item was cleaned. See the list for the reasons. |
| Toast, Undo cannot restore all | Moved {count} items ({size}) to the Recycle Bin. Undo can restore {done} of them. |
| Toast, the program stopped in the clean | The cleaner program stopped. {done} items are in the Recycle Bin. |
| Toast button | Undo |
| Sheet title, run stopped | Clean stopped |
| Sheet body, run stopped | Conqueror stopped the clean because a check after a move failed. {done} items are in the Recycle Bin. |
| Sheet body, detail | "{name}": {text} |
| Sheet buttons, run stopped | Open Recycle Bin, Close |
| After Undo, unpack failed | "{name}" is back, but some long paths are still packed in its ".ravager-long" folder. |

## Kept items

| Where | Text |
| --- | --- |
| Sheet title | Kept items |
| Sheet help | Conqueror never offers these items or anything in them. |
| Empty | No item is on the list. |
| Row button | Remove |
| Removed, toast | Removed "{name}" from the list. Scan again to see it. |
| Buttons | Close |

## Problems

| Where | Text |
| --- | --- |
| Program not found | The cleaner program (ravager.exe) is not next to Conqueror. |
| Different version | This cleaner program is a different version. Update Conqueror. |
| Program failed | The cleaner program stopped: {text} |
| Other work in progress | Wait until the current scan or clean is complete. |

## Why an item stays

Ravager gives a code. Show the text of its row. Put the detail of Ravager (`error`) after the text when there is
one. For a code that is not in the table, show: It could not be cleaned ({code}).

| Code | Text |
| --- | --- |
| `missing` | It is not there now. |
| `blocked` | {app} uses it now. Close {app}, then scan again. |
| `in_use` | A program uses a file in it. |
| `cancelled` | You stopped the clean. |
| `inside_other` | It is in another item of this list. |
| `id_mismatch`, `not_candidate`, `rule_changed`, `group_changed`, `kind_changed`, `review_needs_flag`, `no_rule`, `empty`, `too_small`, `no_proof`, `rule_inside`, `no_evidence`, `system_folder` | It changed after the scan. Scan again. |
| `too_new` | It was used a short time ago. |
| `app_installed` | Its app is installed now. |
| `online_only` | It has files that are only in the cloud. |
| `reparse` | It is a link, or a folder above it is a link. |
| `mount` | A drive is mounted in it. |
| `excluded` | It is on your Always keep list. |
| `contains_excluded` | It holds an item of your Always keep list. |
| `user_work`, `contains_protected` | It holds your files. |
| `secret`, `contains_secret` | It holds keys or passwords. |
| `git` | It holds tracked files of a Git repository. |
| `game_save` | It holds game saves. |
| `vm_disk` | It holds a virtual machine disk. |
| `ai_config` | It holds settings of an AI tool. |
| `root`, `system`, `own_data` | It is a system folder. |
| `not_fixed_drive` | It is not on a fixed drive of this PC. |
| `no_recycle_bin` | The Recycle Bin is off for this drive. |
| `too_large_for_bin` | It is larger than the Recycle Bin of this drive. |
| `bin_full` | The Recycle Bin of this drive has no room for it. Empty the Recycle Bin, then clean again. |
| `bin_unknown` | Conqueror could not read the size of the Recycle Bin of this drive. |
| `permanent_delete`, `unexpected_item` | Windows did not let it go to the Recycle Bin. |
| `path_too_long` | Its path is too long for the Recycle Bin. |
| `no_hold_link` | This drive cannot protect the file during the move. |
| `move_failed` | Windows could not move it. |
| `after_check`, `partial_move` | A check after the move failed. |
