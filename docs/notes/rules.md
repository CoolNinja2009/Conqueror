# Rules (automation)

A rule tells Conqueror to run commands when something happens. For example, a rule can move each new invoice
from Downloads into a folder for the year. This note gives the format of a rules file, the limits, and the safety
steps. `docs/notes/automation-examples.md` has 20 rules that you can copy. `docs/plans/m11-rules-engine.md` has
the design.

## Where the rules are

- The rules folder is `%LOCALAPPDATA%\Conqueror\rules`. With `CONQUEROR_STATE_DIR` set, it is `rules` in that
  folder. `CONQUEROR_RULES_DIR` sets the rules folder directly.
- Each file with the extension `.yaml` or `.yml` is a rules file. A file can have many rules. Put `---` on a
  line between two rules.
- Conqueror reads the folder again when a file changes. Use `:rules reload` to read it at once.
- `:rules new` makes `new-rule.yaml` from a short example. Use `:rules folder` to open the folder.

## The format of a rule

```yaml
name: Sort downloaded invoices        # required; a name is used one time in a file
enabled: true                         # optional; false turns the rule off
on:                                   # one trigger, or a list of triggers
  - folder: "%USERPROFILE%\\Downloads"
    event: created                    # created | changed | deleted | renamed | any (default: created)
    subfolders: false                 # default: false
    settle: 2s                        # wait until the item stops changing (default 2s, 10m at most)
if:                                   # optional; all the conditions must match
  name: "*invoice*.pdf"
do:                                   # one command, or a list
  - ":move D:\\Documents\\Invoices\\{year} {file}"
conflict: keep-both                   # optional: keep-both (default) | skip | replace
```

### Triggers

| Trigger | Keys | The items of the run |
| --- | --- | --- |
| `folder: <path>` | `event`, `subfolders`, `settle` | The item that changed. |
| `schedule: <when>` | `in: <folder>`, `subfolders` | The items in `in`. With no `in`, there are no items. |
| `hotkey: <keys>` | `in: <folder>` | The items in `in`, or else the selection of the active tab. |
| `context: <label>` (or `menu:`) | none | The selected items. The rule shows in the item menu. |
| `download: finished` | none | The downloaded file. It does not fire yet (milestone 12). |
| `transfer: received` | `from: <peer>` | The received files. It does not fire yet (milestone 9). |
| `peer: <name>` | `event: online` | None. It does not fire yet (milestone 9). |

- A path must be a full path. `%NAME%` gives the value of an environment variable. A relative path is an error.
- A `schedule` is one of: `every <time>` (1 minute or more), `hourly`, `daily HH:MM`, `weekdays HH:MM`,
  `weekly mon,fri HH:MM`, `monthly <1-28> HH:MM`. The times are local times. Conqueror does not catch up for the
  time when it was closed. After the computer sleeps past a time, the rule runs one time when it wakes.
- A `hotkey` is modifiers joined by `+`, then one key: `Ctrl+Alt+J`. The modifiers are `Ctrl`, `Alt`, `Shift` and
  `Win`. Use at least one of `Ctrl`, `Alt` or `Win`. The keys are `A` to `Z`, `0` to `9`, `F1` to `F24`, `Space`,
  `Enter`, `Tab`, `Esc`, `Insert`, `Delete`, `Home`, `End`, `PageUp`, `PageDown` and the arrow keys. Two rules
  with the same hotkey are an error in the second rule. A hotkey that is also a key of a command gives a warning.
- A `context` label has 1 to 60 characters. The rule shows in the item menu only when the conditions match all the
  selected items. More than 5 rules go into a "Rules" list in the menu.

### Conditions

All the keys of `if` must match. `any:` holds a list of conditions, and one of them must match. `not:` holds one
condition.

| Key | Value |
| --- | --- |
| `name` | A pattern or a list of patterns for the item name. `*` and `?` work. Case is not important. |
| `path` | A pattern for the full path. |
| `type` | `file`, `folder`, `video`, `image`, `audio`, `document`, `archive`, or a list of extensions (`[pdf, docx]`). |
| `ext` | An extension or a list of extensions. |
| `size` | `"> 10 MB"`, `"< 1 GB"` or `"10 MB..2 GB"`. The units are B, KB, MB, GB and TB (1000), and KiB, MiB and GiB. |
| `modified`, `created` | `"older than 30d"`, `"newer than 2h"`, `"before 2026-01-01"` or `"after 2026-01-01"`. |
| `tags` | A tag or a list of tags. Nothing matches until tags exist (milestone 14). |
| `from` | The name of a peer. Nothing matches until milestone 9. |

### Actions

- Each action is one command, with or without the `:`. Put each command on its own line. A `;` or a line break
  in an action is an error.
- Only these commands can run in a rule: `move`, `copy`, `delete`, `tab new`, `notify`, `clean safe` and `clean auto`. `delete`
  puts the item in the Recycle Bin. `delete permanent` is an error. A command that is not in the list gives "This command can't
  run in a rule."
- `clean safe [folder]` scans the folder (or the PC with no folder) with Ravager, then moves the safe items that no
  program uses to the Recycle Bin. It never moves a "Review first" item, and it opens no list. It runs in the
  background, and its toast has Undo. The rule gets a dry run before its first run. The folder must be a full path.
  Example: `on: { schedule: "weekly sun 10:00" }` and `do: ":clean safe D:\\Projects"`.
- `clean auto <level> [folder]` does the same for the safe items of one level: `surface` (caches), `mid` (also
  package caches, old installers and crash dumps), `deep` (also build output), `extreme` or `all`. The level is
  necessary. Example: `do: ":clean auto surface"` cleans only the caches of the PC.
- `@peer` in a rule is an error until milestone 9.
- `script: sort.lua` runs a Lua script from the rules folder. See "Lua scripts" below.
- Placeholders: `{file}` (the full path), `{name}`, `{stem}` (the name with no extension), `{ext}`, `{dir}`,
  `{year}`, `{month}`, `{day}`, `{date}` (YYYY-MM-DD), `{time}` (HH-MM) and `{rule}`. `{peer}` and `{url}` are for
  the triggers of later milestones. `{sel}`, `{clip}` and an unknown `{word}` are errors.
- A value that replaces a placeholder is always one word. A file named `a; delete b.txt` stays one item. It never
  becomes a new command.
- `move` and `copy` take two orders: `:move <folder> {file}` and `:move {file} <folder>`. When the first word is
  only `{file}`, it is the item, also when the folder has a placeholder, as in `:move {file} D:\Sorted\{ext}`.
- `notify` and `tab new` run one time for each run, not one time for each item. Their placeholders get the first
  item.
- When `{file}` is the only item placeholder of a `move`, `copy` or `delete`, one run is one job with one Undo.

## Limits

| Limit | Value |
| --- | --- |
| The size of a rules file | 256 KB |
| Rules in one file | 100 |
| Rules in all files | 500 |
| The depth of the YAML | 8 |
| The size of one text value | 4096 bytes |
| Folders that rules watch | 60 |
| Runs that wait in the queue | 100 (more are "missed" in the run log) |
| Items in one run | 1000 (more are "missed") |
| Runs of one rule in 60 seconds | 30 (more pause the rule) |
| The run log | the newest 1000 runs, and 200 items for each run |

YAML anchors, aliases and tags are errors. A YAML error stops the file. A rule with a format error does not load,
and the other rules of the file still load. The Rules sheet shows each error as `file, line n: text`.

## Safety

- **Review.** A new rules file that Conqueror did not make needs your review. A file with a Zone.Identifier stream
  (it came from the internet) needs review. A file from a download, an archive or a paired computer needs review.
  Until you choose Turn on in the review sheet, no rule of the file runs, no hotkey is set, and no row shows in
  the item menu. Keep off leaves the file off. Esc is Keep off. Turn on approves only the text that the sheet
  shows. If the file changes while the sheet is open, the sheet shows the new text and the file stays off.
- **Dry run.** A rule that changes files shows what it will do before the first run, and again after each change
  to the rule (a comment or a space is not a change). It also shows for a run of more than 200 items. Run starts
  the rule. Don't run pauses the rule and changes nothing. Esc is Don't run.
- **Recycle Bin only.** A rule never deletes an item permanently.
- **Waits.** A rule does not act while a sheet is open, a job runs, or you drag items.
- **Loops.** An event for an item that a rule made in the last 10 seconds is dropped. A rule that runs more than
  30 times in 60 seconds is paused.
- **Undo.** Moves, copies and deletes of a rule go into the Undo list. Undo of a delete puts the items back from
  the Recycle Bin. The toast of a run has Undo. Each step of a run is one Undo, and Ctrl+Z undoes them from the last.

## Lua scripts

A script is a Lua 5.4 program that does what a list of commands cannot do, for example to sort files by a rule
that has many cases. A script changes files only through commands. It has no other way to change a file.

### Where the scripts are

- A script is a file with the extension `.lua` in the rules folder. It is not in a subfolder.
- A rule names the script as an action: `- script: sort.lua`. The name has 1 to 100 characters and ends in `.lua`.
  It has no `\`, `/`, `:` or `..`. A bad name is a format error of the rule.
- A rule with a script action can change files. So it shows a dry run before the first run.
- A script file is read when the rules folder is read. The Rules sheet has a "Scripts" group with the state of
  each script and the rules that use it.

### Review and version

- A script file needs review in the same cases as a rules file: it is new and Conqueror did not make it, it has
  a Zone.Identifier stream with `ZoneId` 3 or more, it was imported, or an extraction replaced it.
- A rule whose script needs review has the state Needs review and does not run. A rule whose script is not in the
  folder is Off with "The script sort.lua is not in the rules folder."
- The review sheet shows the text of the script and the rules that use it. It warns that a script is a program.
  Turn on approves only the text that the sheet shows. If the file changes, the script stays off.
- A script runs from the bytes that the review checked, not from the file at the time of the run.
- The version of a rule includes the text of its scripts. After an edit of a script, the dry run shows again.

### The `conqueror` table

| Name | Meaning |
| --- | --- |
| `conqueror.items` | The items of the run. Each item has `path`, `name`, `stem`, `ext`, `dir`, `is_dir`, `size`, `modified` and `created`. Times are seconds since 1970 (UTC). |
| `conqueror.rule`, `conqueror.trigger`, `conqueror.peer`, `conqueror.url` | The name of the rule, the trigger, and the peer and link (or `nil`). |
| `conqueror.dry_run` | `true` when Conqueror makes the dry run. The commands do not change files then. |
| `conqueror.run(command, items, ...)` | Runs a command, for example `"move"` or `"tab new"`. `items` is `nil`, a path, an item or a list. The other words are one word each. |
| `conqueror.move(items, folder)`, `conqueror.copy(items, folder)`, `conqueror.delete(items)` | The same as `conqueror.run`. `delete` uses the Recycle Bin. |
| `conqueror.notify(text)`, `conqueror.open_tab(folder)` | Show a message. Open a tab. |
| `conqueror.log(text)` | Adds a line to the run log. `print` does the same. |
| `conqueror.info(path)` | `{ is_dir, size, modified, created }`, or `nil` when the path does not exist. |
| `conqueror.list(folder)` | A list of `{ name, path, is_dir, size, modified }`, 5000 entries at most. |
| `conqueror.now()`, `conqueror.date(seconds)` | The time now. The local date as `{ year, month, day, hour, min, sec, wday }`. |

- A command call returns `ok, result`. The `result` has `done`, `failed`, `skipped` and `message`. A refused call
  returns `false` and a `message`. It does not raise an error.
- A script can run only the commands that a rule can run (`move`, `copy`, `delete`, `tab new` and `notify`). It
  uses the same checks as a rule. It cannot delete permanently. An item and a path word must be a full path. A
  file name with `;` or `{` stays one word.
- A rule with a script and a `schedule` or `in` trigger runs the script also when no item matches. The script can
  read folders with `conqueror.list`.

### The sandbox

- The script has the libraries base, `coroutine`, `string`, `table`, `math` and `utf8`. It has no `io`, `os`,
  `package` or `debug`.
- `dofile`, `loadfile`, `require`, `collectgarbage` and `string.dump` do not exist. `load` reads text only.
  Bytecode gives "Scripts can't load bytecode."
- `pcall` cannot catch a stop. A metatable with `__gc` is refused.
- A pattern function (`find`, `match`, `gmatch`, `gsub`) refuses a text of more than 1 MB.

### The limits of a script

| Limit | Value | The message |
| --- | --- | --- |
| Instructions | 200 000 000 | The script ran too long. |
| Time | 10 seconds, without the time of the commands | The script ran too long. |
| Memory | 64 MB | The script used too much memory. |
| Command calls | 1000 for each run | The script ran too many commands. |
| Log lines | 100 lines of 200 bytes (more are dropped) | |
| `conqueror.list` | 5000 entries | |
| The script file | 256 KB | The script file is too big. |

A script runs on its own thread, so the window stays live. If a long call in C does not stop, Conqueror gives
up the thread after 2 seconds. The run fails and the thread ends later. That thread can use one CPU until the call
ends. A pattern of 1 MB or less can take this long.

### The dry run of a script

Conqueror runs the script with `conqueror.dry_run` set to `true`. Each command call adds its lines to the sheet and
changes nothing. The script gets `true` with `done` as the item count. The sheet says: "The script decides what to
do when it runs. Its run can be different from this list." If the script fails, does not start or runs too long,
the run log has a `failed` row and no sheet opens.

### New texts in the run log

- "The script sort.lua stopped: <reason>", for an error or a limit.
- "The script sort.lua did not stop in time."
- "The script sort.lua can't start."
- "The script did not run a command in the check." (a line of the dry run)
- "N of M failed: <reason>" for a run with failed steps. A move into the same folder is skipped. A folder moved
  into itself fails with "A folder can't go inside itself."
- The log lines of a script are items with the result `done`. A failed script has one item "script sort.lua".
- "Conqueror can't read this file now. It uses the last version that it read." for a rules file or script that
  is locked. The rules stay on.

## The Rules sheet

`:rules show` opens the Rules sheet. It has two tabs.

- **Rules.** Each rule has a name, its file, its trigger in words and a state: On, Paused, Off, Needs review,
  Has errors, Waits for downloads or Waits for the network. The buttons of a row are Pause or Resume, Review and
  Run now. The buttons of the sheet are Pause all (or Resume all), Open folder and Reload. The errors of a rule
  show under it.
- **Run log.** Each row has the time, the rule, the trigger and the result ("Moved 3 items", "2 of 5 failed",
  "Not run: you chose Don't run"). A row opens its items.

A hotkey that another program uses gives the message "Another program uses this hotkey." in a toast and in the
row of the rule. Pause, Pause all and Reload remove the hotkeys, and Resume sets them again.

## Commands

`:run <rule>`, `:rules show`, `:rules log`, `:rules pause`, `:rules resume`, `:rules reload`, `:rules folder`,
`:rules new` and `:notify <text>`. See `docs/notes/commands.md`.

## Checks by a person

- Use Narrator to read the Rules sheet, the dry run sheet and the review sheet.
- Make a schedule rule and let the computer sleep past its time. The rule must run one time when the computer wakes.
