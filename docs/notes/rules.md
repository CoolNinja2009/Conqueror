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
- Only these commands can run in a rule: `move`, `copy`, `delete`, `tab new` and `notify`. `delete` puts the item
  in the Recycle Bin. `delete permanent` is an error. A command that is not in the list gives "This command can't
  run in a rule."
- `@peer` in a rule is an error until milestone 9. `script:` is an error until the Lua task is done.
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
- **Undo.** Moves and copies of a rule go into the Undo list. The toast of a run has Undo.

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
