# Plan: Milestone 11, rules engine

Task: the task list, Milestone 11, "Rules engine: libyaml rules, triggers (folder, schedule, hotkey, context menu,
download finished, received transfer, peer online), conditions, actions as registry commands, dry run, journal and
run log, pause." Specification: PRODUCT_SPEC.md, "Automation" and "Bare commands in the address bar".
Examples: `docs/notes/automation-examples.md` (the main session writes it at the same time; use it for tests when it
exists, and do not write it). The follow-up task "Lua 5.4 scripts" comes after this task.

Build folder: `build-m11-rules` only. Another workflow (m10-code-editor, `build-m10-editor`) changes
`CMakeLists.txt`, `THIRD_PARTIES.md`, `cmake/packaging.cmake`, `src/ui_commands.c`, `src/db.c` (maybe), the work log
and the task list at the same time. In these files, read the file again just before each edit and make small, exact
edits. Do not revert or reformat lines that this task did not write.

## 1. What exists now

- `src/cmd.c`, `cmd.h`: the command registry. `CmdDef.flags` has `CMD_CHANGES_FILES`. `cmd_parse` checks that
  `CMD_ARG_PATH` and `CMD_ARG_FOLDER` words exist on disk (`attrs_of`, with static buffers: UI thread only).
  `cmd_expand` knows only `{sel}`, `{dir}` and `{clip}`.
- `src/ui_commands.c`, `.h`: the table of 106 commands and `ui_cmd_run(id, t, argv, argc, paths, n)`. The `paths`
  argument gives the items directly. `UC_MOVE_TO` and `UC_COPY_TO` with a destination call `ui_xfer_drop`.
  `UC_DELETE` uses only the selection of the tab and opens the delete sheet (`ui_ops_delete`).
- `src/ui_transfer.c`: one transfer job at a time (`X.job`, `ui_xfer_busy`). `transfer_into` opens the conflict
  sheet (`Q`) when a name is taken. The job ends in `ui_xfer_update` (`ops_finished`, near line 791), and
  `record_undo` puts it on the Undo stack (16 entries, in memory). This Undo stack is the "file-operation journal"
  of the spec today. The `transfer_jobs` table of `docs/notes/schema.md` section 6 is not made.
- `src/ui_ops.c`: the delete job (`J.job`) ends in `ui_ops_update` (near line 475).
- `src/plat/plat_watch.h`: `plat_watch_items_start` (ReadDirectoryChangesW). `plat_watch_item` gives the name of
  each changed item, but not the action (added, removed, modified, renamed).
- `src/plat/`: there is no hotkey function, no SHA-256 function and no Mark-of-the-Web reader. `win/base.c` already
  uses bcrypt (`BCryptGenRandom`).
- `src/db.c`: numbered migrations, the last one is 11 ("folder sizes"). `db_post` runs a job on the writer thread.
  The state folder is `%LOCALAPPDATA%\Conqueror`, or `CONQUEROR_STATE_DIR` for tests.
- `src/main.c`: `frame()` calls `ui_ops_update` and `ui_xfer_update` each frame. Line 390 has the list of the open
  sheets (`ui_ops_sheet_open() || ui_xfer_sheet_open() || ...`).
- `src/watch.c` is the video watch history. It is not a folder watcher. Do not use the name "watch" for rules code.
- Tags (milestone 14) and peers (milestone 9) and downloads (milestone 12) do not exist yet.

## 2. Design decisions

### 2.1 Modules

| File | Target | Job |
|---|---|---|
| `src/rules.c`, `rules.h` | `splorer_core` | The rule model. It reads YAML with libyaml, checks rules, parses schedules, hotkeys and conditions, matches items, expands placeholders and makes the canonical hash. No threads, no Bare. |
| `src/rules_engine.c`, `rules_engine.h` | `splorer_core` | The rules thread (folder watches, schedule timer), the event queue, the hook functions, the rules folder, the review state, pause, the rate limit, the database tables and the run log. No Bare. |
| `src/ui_rules.c`, `ui_rules.h` | `Conqueror` | Runs the rule runs on the UI thread through `ui_cmd_run`, shows the dry run sheet, the review sheet and the Rules sheet (list and run log), and gives the rows for the item menu. |
| `src/plat/plat_hotkey.h`, `src/plat/win/hotkey.c` | `conqueror_plat` | Global hotkeys on their own thread. |
| `tests/test_rules.c` | test | Headless tests of `rules.c` and `rules_engine.c`. |

### 2.2 libyaml

- Version 0.2.5, the official release `https://github.com/yaml/libyaml/releases/download/0.2.5/yaml-0.2.5.tar.gz`.
  The SHA-256 that other packagers publish is `c642ae9b75fee120b2d96c712538bd2cf283228d2337df2cf2988e3c02678ef4`.
  Download the file once, calculate its SHA-256 (`cmake -E sha256sum`) and compare. If the two values are not the
  same, stop and report it. Do not put a value in `URL_HASH` that you did not compare with a published value.
- `FetchContent_Declare(libyaml URL ... URL_HASH SHA256=...)`, then `FetchContent_MakeAvailable` is not
  correct here, because libyaml's own CMakeLists.txt adds tests and install rules. Use `FetchContent_Populate`
  through `FetchContent_GetProperties`, or `SOURCE_SUBDIR` that does not exist, so that only the sources come.
  Make our own `add_library(yaml STATIC ...)` with `src/api.c`, `reader.c`, `scanner.c`, `parser.c` (the event
  parser only: no `loader.c`, `emitter.c`, `dumper.c`, `writer.c`). Definitions: `YAML_DECLARE_STATIC`,
  `YAML_VERSION_MAJOR=0`, `YAML_VERSION_MINOR=2`, `YAML_VERSION_PATCH=5`, `YAML_VERSION_STRING="0.2.5"`. Include
  folder `include` as `SYSTEM PUBLIC`, and `YAML_DECLARE_STATIC` as a PUBLIC definition. `/W0` as for sqlite3.
  Link `yaml` to `splorer_core`.
- Put the block next to the SQLite block in `CMakeLists.txt`, with a comment in the same style.
- `THIRD_PARTIES.md`: a row "libyaml 0.2.5 | Reading rules files | MIT | fetched by CMake, built into
  Conqueror.exe".
- `cmake/packaging.cmake`: add `"${libyaml_SOURCE_DIR}/License|libyaml.txt"` to `splorer_notices`. Check the file
  name in the tarball (it is `License` in 0.2.5).

### 2.3 Where rules files are, and how they are read

- The rules folder is `<state folder>\rules` (the parent of `db_file()` plus `rules`). `CONQUEROR_RULES_DIR`
  overrides it for tests. The engine makes the folder when it does not exist.
- The engine reads each `*.yaml` and `*.yml` file directly in the folder (not subfolders).
- A file has one or more YAML documents (`---`). Each document is one rule (a mapping) or a list of rules (a
  sequence of mappings).
- Use the libyaml event parser (`yaml_parser_parse`), not the document loader. Build a small tree of our own.
  Limits, for the security of files that come from other people:
  - a file of 256 KB or less; 100 rules in a file; 500 rules in all;
  - a depth of 8 or less; a scalar of 4096 bytes or less;
  - an anchor, an alias or a tag (other than the plain ones) is an error: "Rules files can't use anchors,
    aliases or tags.";
  - the text must be valid UTF-8 (libyaml checks it).
- An error in one rule does not stop the other rules of the file. A YAML syntax error stops the file. Each error
  has the file name, the line, the column and one sentence.

### 2.4 The rule format

```yaml
name: Sort downloaded invoices        # required; unique in its file
enabled: true                         # optional; false: the rule is off
on:                                   # one trigger, or a list of triggers
  - folder: "%USERPROFILE%\\Downloads"
    event: created                    # created | changed | deleted | renamed | any   (default: created)
    subfolders: false                 # default false
    settle: 2s                        # wait until the item stops changing (default 2s, at most 10m)
if:                                   # optional; all must match
  name: "*invoice*.pdf"               # a glob, or a list of globs (any of them)
do:                                   # one command, or a list; each is a registry command
  - ":move {file} D:\\Documents\\Invoices\\{year}"
conflict: keep-both                   # optional: keep-both (default) | skip | replace
```

Triggers (the key of the mapping gives the kind):

| Trigger | Keys | Items of the run | State in this task |
|---|---|---|---|
| `folder: <path>` | `event`, `subfolders`, `settle` | the changed item | fires |
| `schedule: <when>` | `in: <folder>`, `subfolders` | the items in `in` (none without `in`) | fires |
| `hotkey: <keys>` | `in: <folder>` | the items in `in`, or else the selection of the active tab | fires |
| `context: <label>` | none | the selection, or the items of the item menu | fires |
| `download: finished` | none | the downloaded file | parses, checks, has a hook, does not fire |
| `transfer: received` | `from: <peer>` | the received files | parses, checks, has a hook, does not fire |
| `peer: <name or any>` | `event: online` | none | parses, checks, has a hook, does not fire |

- Paths: `%NAME%` is expanded with `plat_env_expand`. A relative path is an error.
- `schedule` grammar: `every <duration>` (1 minute or more; `cmd_duration`), `hourly`, `daily HH:MM`,
  `weekdays HH:MM`, `weekly <mon,tue,...> HH:MM`, `monthly <1-28> HH:MM`. Times are local. There is no catch-up
  for the time when Conqueror was closed. When the computer was asleep past a time, the rule runs one time when
  it wakes, not one time for each missed time.
- `hotkey` grammar: modifiers `Ctrl`, `Alt`, `Shift`, `Win` joined by `+`, then one key: `A`-`Z`, `0`-`9`,
  `F1`-`F24`, `Space`, `Enter`, `Tab`, `Esc`, `Insert`, `Delete`, `Home`, `End`, `PageUp`, `PageDown`, `Up`,
  `Down`, `Left`, `Right`. At least one of `Ctrl`, `Alt` or `Win` is necessary. Case is not important. A hotkey
  that is the same as a registry command's `keys` text is a warning (the global hotkey wins). Two rules with the
  same hotkey is an error in the second rule.
- `context` label: 1 to 60 characters, no line break.

Conditions (`if:`). All keys must match. `any:` holds a list of condition mappings, and one of them must match.
`not:` holds one condition mapping.

| Key | Value | Notes |
|---|---|---|
| `name` | a glob or a list of globs | on the item name, case is not important; `*` and `?` |
| `path` | a glob or a list of globs | on the full path |
| `type` | `file`, `folder`, `video`, `image`, `audio`, `document`, `archive`, or a list of extensions (`[pdf, docx]`) | `video` uses `watch_is_video`; give the other groups as a fixed list of extensions in `rules.c` |
| `size` | `"> 10 MB"`, `"< 1 GB"`, `"10 MB..2 GB"` | units B, KB, MB, GB, TB, decimal (1000) and binary (KiB, MiB, GiB) |
| `modified`, `created` | `"older than 30d"`, `"newer than 2h"`, `"before 2026-01-01"`, `"after 2026-01-01"` | durations through `cmd_duration` plus `d` and `w` |
| `tags` | a tag or a list of tags | parses and checks; matches nothing until tags exist (milestone 14); see 2.9 |
| `from` | a peer name | matches the peer of the event (milestone 9); otherwise nothing |

Actions (`do:`):

- A string is a registry command, with or without the `:`. One string is one command. `;` and line breaks in an
  action string are an error ("Put each command on its own line.").
- `- script: <file>.lua` is the place for the Lua task. In this task it is an error: "Lua scripts come in a
  later version." (see 2.9).
- Only commands with the new flag `CMD_IN_RULES` can be in a rule. In this task: `move`, `copy`, `delete` (to the
  Recycle Bin only: `delete permanent` is an error), `tab new`, and the new `notify <text>`. Another command gives
  "This command can't run in a rule." Other commands get the flag in later tasks, after their unattended path
  is made.
- `@peer` in a rule is an error until milestone 9 (`CMD_NO_PEERS`, as on the `:` line).

Placeholders in actions: `{file}` (the full path of the item), `{name}` (the name), `{stem}` (the name without
the extension), `{ext}` (the extension without the dot), `{dir}` (the folder of the item), `{year}`, `{month}`,
`{day}`, `{date}` (YYYY-MM-DD), `{time}` (HH-MM) of the run, in local time, and `{rule}`. `{peer}` and `{url}` are
for the later triggers (empty now). `{sel}` and `{clip}` are an error in a rule. An unknown `{word}` is an error.

### 2.5 Placeholders can't make new commands (security)

Do not put values into the command text and parse it again. A file name can contain `;`, quotes or `{`.

1. At load time, split each action into words with the `cmd` tokenizer and find its `CmdDef`. Add a field to
   `CmdContext`: `bool syntax_only`. With it, `cmd_parse` checks names, subcommands, the count of words and the
   types, but it does not look at the disk for `CMD_ARG_PATH` and `CMD_ARG_FOLDER`. Words with placeholders pass
   the type check.
2. At run time, expand the placeholders in each word separately. One word stays one argument (`argv[i]`).
3. Then check the expanded path words: each must be a full path after `path_normalize`. A destination folder that
   does not exist is made by the run (it shows in the dry run as "Make the folder ...").

Batching: when the only per-item placeholder of an action is `{file}`, and `{file}` is a whole word in the
`items` position of `move`, `copy` or `delete`, the run gives all items of the run in one `ui_cmd_run` call
(`paths`, `n`). Then one rule run is one transfer job and one Undo entry. Otherwise the action runs one time for
each item, in order.

### 2.6 Rule identity, state, review and the dry run

- A rule is known by its file name (relative to the rules folder) and its `name`.
- The canonical text of a rule is made from the parsed rule (triggers, conditions, actions, `conflict`), not from
  the file bytes. A change to a comment or to spaces does not change it. `rules_hash` is the SHA-256 of the
  canonical text (`plat_sha256`, through bcrypt).
- State of a file (table `rule_files`): `source` (`local`, `created`, `internet`, `download`, `archive`, `peer`)
  and `reviewed_hash` (the SHA-256 of the file bytes when the user turned it on).
- Needs review: a file is in the "needs review" state when one of these is true. No rule of that file runs, no
  hotkey is registered, and no item-menu row shows.
  - The file is new to the engine (no row in `rule_files`) and Conqueror did not make it (`:rules new`).
  - The file has a `Zone.Identifier` stream with `ZoneId` 3 or more (`plat_zone_id`). Then `source` is
    `internet`, and the review sheet says so.
  - The file came through `rules_import(path, source)` (the hook for downloads, archives and peers).
  - The bytes of a file with `source` other than `local` and `created` changed since the review.
- A file that the user changes in a text editor, with no `Zone.Identifier`, and with `source` `local` or
  `created`, stays reviewed. Its rules show the dry run again when their hash changed.
- State of a rule (table `rule_state`): `paused` (0 or 1) and `accepted_hash` (the hash of the rule when the user
  accepted its dry run). `enabled: false` in the file turns a rule off and the engine shows "Off".
- The dry run: a rule that has an action with `CMD_CHANGES_FILES` shows the dry run sheet before it changes files
  when `accepted_hash` is not its hash now. The sheet also shows each time a run has more than 200 items.
  - Run: the engine saves `accepted_hash` and runs.
  - Don't run: nothing changes, the rule is paused, and the run log has "declined".
  - Events of the same rule that come while the sheet is open join the same run (200 items at most; then
    "missed" in the run log).
- Pause: one rule (`rule_state.paused`) or all rules (setting `rules.paused`). Events of a paused rule are
  dropped. They are not kept for later. All hotkeys are removed while all rules are paused, and the hotkey of a
  paused rule is removed.

### 2.7 Threads

- The rules thread (`rules_engine.c`): it holds the folder watches (`plat_watch_items_start` with the new item
  action), one watch on the rules folder, and one `PlatEvent` to wake it. It waits with `plat_wait_any` and a time
  limit that is the time of the next schedule. At most 60 folder watches (`plat_wait_any` takes 64 objects);
  a 61st folder is an error in that rule. Two rules on the same folder share one watch (`subfolders` true wins).
- For folder events, the rules thread waits for `settle` (the size and the write time did not change, and the
  file opens for reading), skips names of partial downloads (`*.crdownload`, `*.part`, `*.partial`, `*.tmp`,
  `~$*`), gets the item information (`plat_path_info`) and matches the conditions. For schedule and hotkey rules
  with `in`, it lists the folder (`plat_dir_open`) on the rules thread.
- The rule set is not changed after it is made. The UI thread parses the files (because `cmd_parse` uses static
  buffers), makes a new set and gives it to the rules thread under a `PlatLock`. A reference count frees the old
  set. A change in the rules folder wakes the UI (`app_wake`) and the UI reloads 500 ms later.
- The hotkey thread (`plat/win/hotkey.c`): it makes its message queue, then `RegisterHotKey(NULL, ...)` on that
  thread, and `GetMessageW`. Add and remove go to the thread with `PostThreadMessageW` and wait for the result
  (so `RegisterHotKey` runs on the thread that gets `WM_HOTKEY`). `WM_HOTKEY` calls the callback. Stop with
  `WM_QUIT`. A hotkey that another program has gives `PLAT_ERR_ALREADY_EXISTS` (ERROR_HOTKEY_ALREADY_REGISTERED,
  1409: add the constant), and the Rules sheet shows "Another program uses this hotkey."
- Events (`RuleEvent`: rule key, trigger kind, items, peer, url) go into one queue under a lock: from the rules
  thread, the hotkey thread and the hook functions (any thread). The queue holds 100 runs at most; the next ones
  are "missed" in the run log. Each push calls the wake function (`app_wake`).
- The UI thread (`ui_rules_update`, each frame, after `ui_xfer_update` in `main.c`) takes runs from the queue and
  runs them one at a time. It never runs an action while a sheet is open (the list of `main.c` line 390: make it
  one function, `app_sheet_open`), while `ui_xfer_busy()`, or while a delete job runs. It waits and calls
  `bare_wake_in`.
- Database writes go through `db_post` (the writer thread). Shut down in this order: hotkey thread, rules thread,
  queue, then `db_close`.

### 2.8 Running actions on the UI thread (unattended mode)

- New in `ui_commands.h`: `ui_cmd_unattended_begin(OpsConflict how)`, `ui_cmd_unattended_end()`,
  `bool ui_cmd_unattended(OpsConflict *how)`. The rule run calls `ui_cmd_run` between begin and end. This is the
  same code path as the menu and the `:` line. Do not add a second path for an action.
- `ui_transfer.c`, `transfer_into`: in unattended mode, do not open the conflict sheet. Use the rule's `conflict`
  value (`keep-both` by default).
- `ui_commands.c`, `UC_DELETE`: when `paths` are given, delete these items (new `ui_ops_delete_paths(paths, n,
  permanent)` in `ui_ops.c`; the menu path keeps the selection). In unattended mode, do not open the delete
  sheet, because the accepted dry run was the confirmation. A rule can never delete permanently: `ui_cmd_run`
  refuses `permanent` in unattended mode too (a second guard).
- Outcome: `ui_transfer.c` and `ui_ops.c` keep the result of the last job that ended (`OpsResult`, a sequence
  number, and up to 200 pairs of from and to paths). New `bool ui_xfer_last(UiJobOutcome *out)` and
  `bool ui_ops_last(UiJobOutcome *out)`. The rule run waits until the sequence number changes, then writes the
  run log.
- Undo: moves and copies of a rule go on the Undo stack as before, so Ctrl+Z undoes the last one. The toast says
  which rule did it: "Rule "Sort downloaded invoices" moved 3 items." with Undo.
- Loops and floods:
  - The loop guard: a folder event for a path that a rule run made in the last 10 seconds is dropped.
  - The rate limit: a rule that runs more than 30 times in 60 seconds is paused, and the run log says "Paused: it
    ran too often."
  - `notify` and `tab new` run at most one time for each run (not one time for each item).

### 2.9 Hooks for later milestones (clean places)

In `rules_engine.h`, callable from any thread, tested in `test_rules.c`, but not called by the app in this task:

```c
void rules_on_download_finished(const wchar_t *path, const char *url);          /* milestone 12 */
void rules_on_transfer_received(const wchar_t *const *paths, int n, const char *peer);   /* milestone 9 */
void rules_on_peer_online(const char *peer);                                    /* milestone 9 */
bool rules_import(const wchar_t *path, RuleSource source);   /* copies a rules file in; it needs review */
void rules_set_tag_reader(RulesTagReader fn);                /* milestone 14: tags of an item */
void rules_set_script_runner(RulesScriptRunner fn);          /* the Lua task: runs `script:` actions */
```

- The action kinds are an enum: `RULE_ACT_COMMAND`, `RULE_ACT_SCRIPT`. When no script runner is set, a
  `script:` action is the error of 2.4. The Lua task sets the runner and removes the error. The run loop has one
  `switch` on the kind.
- A `tags` condition gives the warning "Tags come in a later version. This condition matches nothing now." while
  no tag reader is set.

### 2.10 Database (one new migration)

Take the next free migration number when you edit `src/db.c` (12 now; the m10 workflow can take 12 first: read the
file again just before the edit). Add a section to `docs/notes/schema.md`.

```sql
CREATE TABLE rule_files (
  file TEXT PRIMARY KEY,                 -- the name in the rules folder
  source TEXT NOT NULL CHECK (source IN ('local','created','internet','download','archive','peer')),
  reviewed_hash TEXT,                    -- SHA-256 of the bytes when turned on; NULL: needs review
  added_at INTEGER NOT NULL);
CREATE TABLE rule_state (
  file TEXT NOT NULL, name TEXT NOT NULL,
  paused INTEGER NOT NULL DEFAULT 0,
  accepted_hash TEXT,                    -- the rule's hash when its dry run was accepted
  updated_at INTEGER NOT NULL,
  PRIMARY KEY (file, name));
CREATE TABLE rule_runs (
  id INTEGER PRIMARY KEY, file TEXT NOT NULL, name TEXT NOT NULL,
  trigger TEXT NOT NULL,                 -- folder | schedule | hotkey | context | download | transfer | peer | manual
  outcome TEXT NOT NULL CHECK (outcome IN ('done','partial','failed','declined','paused','missed','nothing')),
  items INTEGER NOT NULL DEFAULT 0, done INTEGER NOT NULL DEFAULT 0, failed INTEGER NOT NULL DEFAULT 0,
  message TEXT, started_at INTEGER NOT NULL, finished_at INTEGER);
CREATE INDEX idx_rule_runs_started ON rule_runs(started_at DESC);
CREATE TABLE rule_run_items (
  run_id INTEGER NOT NULL REFERENCES rule_runs(id) ON DELETE CASCADE,
  action TEXT NOT NULL, src_path TEXT, dst_path TEXT,
  outcome TEXT NOT NULL CHECK (outcome IN ('done','skipped','failed')), error_code INTEGER);
```

Keep the newest 1000 runs and 200 items for each run. Delete older rows in the same writer job.

### 2.11 Commands (rows in `src/ui_commands.c`)

| Command | Flags | Result |
|---|---|---|
| `:run <rule>` | `CMD_CHANGES_FILES` | Runs the rule now (trigger "manual"), with the dry run when 2.6 asks for it. Completion gives rule names. |
| `:rules show` | | Opens the Rules sheet. |
| `:rules log` | | Opens the Rules sheet on Run log. |
| `:rules pause` / `:rules resume` | | Pauses or resumes all rules. |
| `:rules reload` | | Reads the rules folder again. |
| `:rules folder` | | Opens the rules folder in a new tab. |
| `:rules new` | `CMD_CHANGES_FILES` | Makes `new-rule.yaml` (a free name) from a short template, marks it `created`, and opens the folder. |
| `:notify <text>` | `CMD_IN_RULES` | Shows the text as a toast. |

Add `CMD_IN_RULES` to `move`, `copy`, `delete`, `tab new` and `notify`. Update `docs/notes/commands.md`.

### 2.12 User interface (`src/ui_rules.c`)

There is no wording note for rules. Use these strings. They follow the style of `docs/notes/m5-wording.md`.

- Rules sheet. Title "Rules". Two tabs: "Rules" and "Run log". Each row: the rule name, the file name, the
  triggers in words ("When a file is added to Downloads", "Every day at 09:00", "Ctrl+Alt+I", "In the item menu"),
  and the state: "On", "Paused", "Off", "Needs review", "Has errors", "Waits for downloads" (or "...for the
  network") for triggers that do not fire yet. Row buttons: "Pause" or "Resume", "Review" (needs review),
  "Run now". Header: "Pause all" or "Resume all", "Open folder", "Reload". A rule with errors shows each error
  under it: "invoices.yaml, line 7: ...".
- Run log rows: the time, the rule, the trigger, the outcome ("Moved 3 items", "2 of 5 failed", "Not run: you
  chose Don't run", "Missed: too many changes at the same time"). A row opens its items.
- Dry run sheet. Title "Check what this rule does". Body: "Rule "{name}" will:" and up to 8 lines such as "Move
  invoice-03.pdf to D:\Documents\Invoices\2026", "Make the folder D:\Documents\Invoices\2026", "Put old.log in the
  Recycle Bin", then "and {n} more". With `conflict: replace`, a caution line: "Items with the same name in the
  destination will be replaced." Buttons: "Run" and "Don't run". Under the buttons: "If you choose Don't run,
  the rule is paused."
- Review sheet. Title "Review this rule file". Body: where it came from ("It came from the internet." / "from a
  download" / "from an archive" / "from {peer}" / "Conqueror didn't make it."), then the file text, read only,
  in the monospace font, and the rules in words. Buttons: "Turn on" and "Keep off".
- Item menu (`ui_context.c`): the `context` rules whose conditions match all selected items show at the end of the
  menu, before "Show more options", with the rule's label and the automation icon. More than 5 rows go into a
  "Rules" submenu.
- Toasts: "Rule "{name}" moved 3 items." (Undo), "Rule "{name}" is paused. It ran too often.", "All rules are
  paused.", "A new rule file needs review." (button "Review").
- Accessibility: every sheet control has a name (`.a11y`), as in the other sheets. The keyboard reaches every
  button. Esc closes a sheet as "Don't run" or "Keep off".

## 3. Steps

### Step 1 (hard): libyaml and the platform functions

Files: `CMakeLists.txt`, `THIRD_PARTIES.md`, `cmake/packaging.cmake`, `src/plat/plat_hotkey.h` (new),
`src/plat/win/hotkey.c` (new), `src/plat/plat_watch.h`, `src/plat/win/watch.c`, `src/plat/plat_file.h`,
`src/plat/win/file.c`, `src/plat/plat_base.h`, `src/plat/win/base.c`, `tests/test_plat.c`.

1. Add libyaml as 2.2 says. Do not link it to a target other than `splorer_core` yet, but build it.
2. `plat_watch.h`: add `PlatWatchAction` (`ADDED`, `REMOVED`, `MODIFIED`, `RENAMED_OLD`, `RENAMED_NEW`) and
   `plat_watch_item_ex(w, pos, name, len, action)`. Keep `plat_watch_item` as it is.
3. `plat_hotkey.h`: `PlatHotkeys *plat_hotkeys_start(void (*fired)(int id, void *ctx), void *ctx)`,
   `PlatErr plat_hotkey_add(PlatHotkeys *, int id, uint32_t mods, uint32_t key)`, `plat_hotkey_remove`,
   `plat_hotkeys_stop`. Platform-free key codes (`PLAT_KEY_A`..., `PLAT_MOD_CTRL`...) in the header; the Windows
   file maps them to virtual keys and adds `MOD_NOREPEAT`.
4. `plat_file.h`: `int plat_zone_id(const PlatChar *path)` reads `path:Zone.Identifier` and gives `ZoneId`, or -1
   when there is no stream. Read 4 KB at most.
5. `plat_base.h`: `bool plat_sha256(const void *data, size_t n, uint8_t out[32])` through `BCryptHash` (or
   `BCryptCreateHash`). Add `PLAT_ERR_HOTKEY_ALREADY_REGISTERED 1409u`.
6. Tests in `test_plat.c`: the watch action for add, remove, rename and write on a `%TEMP%` fixture; a zone stream
   written to a fixture file (ZoneId=3) and a file with no stream; SHA-256 of "abc" and of "" against the
   published values; hotkeys: start, add `Ctrl+Alt+Shift+F24` (not likely to be in use), remove, stop. Do not
   send real key presses in the test.

Checks: `cmake --build build-m11-rules --config Release`; `ctest --test-dir build-m11-rules -C Release` (all,
`check_plat` too). The installer notice: run `cpack` (or the install step to a `%TEMP%` folder) and find
`licenses\libyaml.txt`.

### Step 2 (normal): the rule model (`rules.c`)

Files: `src/rules.c` (new), `src/rules.h` (new), `src/cmd.c`, `src/cmd.h`, `CMakeLists.txt` (add `rules.c` to
`splorer_core`, add `rules` to the test list), `tests/test_rules.c` (new).

1. `cmd.h`, `cmd.c`: add `CMD_IN_RULES` and `CmdContext.syntax_only` (2.5). Keep all present `test_commands`
   cases green.
2. `rules.h`: `RuleSet`, `Rule`, `RuleTrigger`, `RuleCond`, `RuleAction`, `RuleItem` (path, is_dir, size, times,
   peer), `RuleIssue` (file, line, column, text, error or warning). Functions: `rules_parse_file(text, len,
   file_name, RuleSet *)` (adds to the set), `rules_free`, `rules_match(rule, item, now)`,
   `rules_expand(action, item, run time, argv out)`, `rules_hash(rule, out[32])`, `rules_next_time(trigger, now)`,
   `rules_hotkey_parse`, `rules_describe(rule, out)` (the trigger in words for the UI).
3. The YAML reading, limits and format of 2.3 and 2.4. The placeholder rules of 2.5. The canonical text and hash
   of 2.6.
4. `test_rules.c` (register a small command table, as `test_commands.c` does): the spec's example rule; each
   trigger kind; each condition; each error message (anchors, aliases, tags, depth, size, unknown key, unknown
   placeholder, `{clip}`, `;` in an action, `delete permanent`, a command without `CMD_IN_RULES`, a relative
   folder, a bad schedule, a bad hotkey, two same names); placeholders with a file named `a; delete b {x}.txt`
   (it stays one word); the hash does not change for a new comment and changes for a new action; `next_time` for
   each schedule form across a month end and a daylight-saving change (use fixed dates); a fuzz-like loop that
   parses 2000 random byte mutations of the example and must not crash or leak (run it under the Debug CRT leak
   check). When `docs/notes/automation-examples.md` exists, parse each `yaml` block of it: no YAML or format
   errors. Errors of the kind "This command can't run in a rule" are allowed; print them.

Checks: build; `ctest` all green; `test_rules` in Debug too (`--config Debug` in the same build folder).

### Step 3 (hard): the engine (`rules_engine.c`), the database and the hooks

Files: `src/rules_engine.c` (new), `src/rules_engine.h` (new), `src/db.c`, `docs/notes/schema.md`,
`CMakeLists.txt` (add `rules_engine.c`), `tests/test_rules.c`.

1. The migration and the tables of 2.10.
2. The rules folder, the file scan, `rule_files` and `rule_state`, the review rules of 2.6 and
   `rules_import`. `rules_import` copies the file with `plat_move` flags for a copy (or `ops_new_data`) to a free
   name, and never overwrites a file.
3. The rules thread, the queue, the wake, settle, partial-download names, the loop guard, the rate limit and pause
   (2.6, 2.7, 2.8). The interface for the UI: `rules_engine_start(wake)`, `rules_engine_stop()`,
   `rules_engine_set(RuleSet *)` (the UI gives a new set), `bool rules_next_run(RuleRun *)`,
   `rules_run_done(run, outcome)` (writes the run log), `rules_pause_all(bool)`, `rules_pause(rule, bool)`,
   `rules_review(file, bool on)`, `rules_accept(rule)`, the list of rules with state for the Rules sheet, and
   the run log query (through `db_call` on the writer thread).
4. The hooks of 2.9.
5. Tests (headless, `CONQUEROR_STATE_DIR` and `CONQUEROR_RULES_DIR` under `%TEMP%`): a folder rule gets a run
   for a new file after settle; a `.crdownload` file gives no run until it is renamed; a paused rule gives no
   run; a needs-review file gives no run; a file with a zone stream needs review; `rules_import` needs review; an
   edit of a reviewed `local` file keeps it on but a changed hash asks for the dry run (`rules_next_run` says
   so); 40 quick events pause the rule (rate limit); the loop guard drops an event for a path in the recent list;
   the three hooks give runs with the right items and peer; a schedule `every 1m` with an injected clock (give
   the engine a clock function for tests); stop and start the engine 20 times with watches open (no leak, no
   hang). Delete the fixture folders at the end.

Checks: build; `ctest` all green in Release and Debug; the shutdown order of 2.7 (no thread left after
`rules_engine_stop`, checked in the test).

### Step 4 (hard): running rules in the app (unattended mode)

Files: `src/ui_rules.c` (new), `src/ui_rules.h` (new), `src/ui_commands.c`, `src/ui_commands.h`,
`src/ui_transfer.c`, `src/ui_ops.c`, `src/app.h`, `src/main.c`, `CMakeLists.txt` (add `ui_rules.c`).

1. The unattended mode, `ui_ops_delete_paths`, the two guards against permanent delete, and the job outcomes of
   2.8.
2. `app_sheet_open()` from the list of `main.c` line 390 (one function, used at line 390 and by the rules).
3. `ui_rules_init` (after `ui_commands_init`; it loads the rules 1 second after the first frame, so start-up time
   does not change), `ui_rules_update` (each frame, after `ui_xfer_update`), `ui_rules_shutdown` (before
   `db_close`).
4. The run loop: take a run, check pause and review again, make the plan (expanded `argv` for each action, the
   batching of 2.5, the folders to make), show the dry run when 2.6 asks for it, make the folders
   (`plat_make_dirs`), run each action through `ui_cmd_run` in unattended mode, wait for the job outcome, write the
   run log, show the toast.
5. The command rows and handlers of 2.11. Read `src/ui_commands.c` again just before each edit, because the m10
   workflow adds rows too. Add the new `UiCmd` values at the end of the enum, before `UC_COUNT`.
6. A temporary dry run sheet is enough in this step (the full sheets come in step 5), but its Run and Don't run
   must work.

Checks: build; `ctest` all green. In the app, with `CONQUEROR_STATE_DIR` and `CONQUEROR_RULES_DIR` under
`%TEMP%` and a `%TEMP%` fixture folder (never the real Downloads folder):
- A `created` folder rule with `:move {file} <fixture>\out\{year}`: copy 3 files into the watched folder. The dry
  run shows; Run moves them into a new `2026` folder (one transfer job); Ctrl+Z moves them back.
- Don't run: nothing moves, and the rule is paused.
- `conflict: skip` with a name that is taken: the item stays, and the run log says "skipped".
- A `delete` rule puts the item in the Recycle Bin (check, then restore it), and `delete permanent` is refused at
  load time.
- A file named `a; delete b.txt` is moved as one item.
- While the conflict sheet of a manual paste is open, a rule event waits and runs after the sheet closes.
- Check navigation still works: an empty folder, a nested folder, an invalid path, Back and Up.

### Step 5 (normal): the sheets, the item menu, the hotkeys, the documents

Files: `src/ui_rules.c`, `src/ui_context.c`, `src/main.c`, `README.md`, `docs/notes/commands.md`,
`docs/notes/rules.md` (new: the rule format for users, from 2.4, with the limits), the work log, the task list.

1. The Rules sheet, the run log, the dry run sheet and the review sheet of 2.12, in Liquid and Normal, dark and
   light, with `.a11y` names.
2. The item-menu rows of `context` rules.
3. Hotkey rules: register through `plat_hotkey_add` when a rule is on and reviewed; remove them on pause, on
   reload and at shutdown.
4. Documents: `docs/notes/rules.md`, a short "Automation" section in README.md, `docs/notes/commands.md`.
   The work log entry (STE). The task list: mark the rules engine task `[x]` (read the file again just before the edit).

Checks: build; `ctest` all green. Bare captures of each sheet in Liquid dark and Normal light, and a short
recording with real interactions: open `:rules show`, pause and resume a rule, open the run log, review a file
with a zone stream (made on the fixture with `Set-Content -Stream Zone.Identifier`), accept a dry run. A
fixed-clock recording for the sheet transitions. A hotkey rule (`Ctrl+Alt+Shift+F24`, `notify`) fired with
`SendInput` from a test script gives the toast; pause all removes the hotkey (a second `RegisterHotKey` from the
script now works). An item-menu rule shows only for matching items. Axe.Windows (or the UI Automation script of
milestone 5) on the three sheets: 0 errors. Navigation: an empty folder, a nested folder, an invalid path, Back
and Up.

## 4. Risks

### Data loss

- A rule moves or deletes files with no person at the machine. Guards: the dry run before the first run and
  after each change of the rule; the dry run again for more than 200 items; delete goes to the Recycle Bin only
  (two guards); `replace` only when the rule says so, with a caution line in the dry run; Undo for moves and
  copies; the run log with each item.
- A file that is still being written (a download) is moved too early. Guards: `settle`, the names of partial
  downloads, and the shell's own sharing check (the item fails and the run log says so).
- A rule makes a loop (it moves files into its own watched folder) or a flood. Guards: the loop guard and the
  rate limit.
- An action runs while the user works in a sheet. Guard: the rule waits while any sheet is open or a job runs.
- Two workflows edit `ui_commands.c`, `CMakeLists.txt` and `db.c` at the same time. Guard: read again before each
  edit; small edits; the next free migration number.

### Threading

- `cmd_parse` and `attrs_of` use static buffers: parse rules on the UI thread only.
- The rule set is shared: it is not changed after it is made, and it has a reference count.
- `RegisterHotKey` must run on the thread that reads `WM_HOTKEY`: add and remove go through that thread.
- `plat_wait_any` takes 64 objects at most: 60 folder watches at most.
- Shutdown: stop the hotkey thread and the rules thread before `db_close`; the queue is empty after stop.

### Security

- Rules files from other people: the YAML limits of 2.3, no anchors or aliases (no "billion laughs"), and the
  needs-review state for each new file and for each file with a zone stream.
- Placeholder values never become new commands or new arguments (2.5).
- Only commands with `CMD_IN_RULES` run in a rule. No command that opens or runs a program is in the list.
- `{clip}` and `{sel}` are refused in rules. `@peer` is refused until milestone 9.

## 5. Parts that need the owner at the machine

- A Narrator check, by ear, of the Rules sheet, the dry run sheet and the review sheet.
- A schedule rule across a real sleep and wake of the computer (the test uses an injected clock).
