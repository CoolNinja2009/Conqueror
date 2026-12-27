# Milestone 14: Workspaces, plugins and portable mode

This plan is for the task list item "Workspaces, the plugin API on the command registry, portable mode." The
requirement is PRODUCT_SPEC.md, "Workspaces, plugins and portable mode".

## 1. Decisions

- Each part has one core module in `splorer_core` (no Bare, no Windows headers), so that the headless tests can
  check it, and one UI module.

| Part | Core | UI | Platform |
|---|---|---|---|
| Workspaces | `src/workspace.c`, `src/workspace.h` | `src/ui_workspace.c`, `src/ui_workspace.h` | (none) |
| Plugins | `src/plugins.c`, `src/plugins.h` | `src/ui_plugins.c`, `src/ui_plugins.h` | `plat_sig_verify_p256` in `src/plat/win/hash.c` |
| Portable mode | `src/portable.c`, `src/portable.h` | rows in `src/ui_settings.c` | (none: `plat_exe_path`, `plat_env_set`) |

- All actions are commands in `src/ui_commands.c`: `:workspace ...`, `:plugin ...` and `:portable ...`. The
  palette, the menus and the `:` line run these commands.
- Migration 15 of `src/db.c` adds the tables of workspaces and plugins. All writes go through `db_post`. The loads
  use `db_call`, as the rules in `src/db.h` tell.
- A plugin script runs in the Lua sandbox of `src/script.c`. A plugin command runs through the run code of the
  rules (`src/ui_rules.c`), so it gets the same dry run, the same unattended command calls, the same Undo and the
  same run log as a rule.

## 2. Workspaces

1. A workspace has a name (1 to 60 characters, case is not important) and a layout:
   - the open tabs, in order: for each tab its location (Home, This PC or a folder), its sort, its view and its
     column widths;
   - the active tab;
   - the split view: on or off, the location and view of the second pane, and the pane that has focus;
   - the panes: the sidebar and the preview pane (shown or not) and their widths (`ui_edges.c`).
2. A workspace keeps only the location of each tab, not its Back and Forward history. A switch is a new start
   for each tab, as a tab from a pin.
3. Tables (migration 15):
   - `workspaces (name PK NOCASE, active, split, pane, sidebar, preview, sidebar_w, preview_w, created_at,
     updated_at)`;
   - `workspace_tabs (workspace, position, kind, path, sort, sort_desc, view_mode, view_widths)`. Position -1 is
     the second pane. A save replaces all rows of the workspace in one job.
4. The setting `workspace.current` keeps the name of the workspace that is open now, or "".
5. A switch (`:workspace open <name>`) does these steps:
   1. When a workspace is open, save the layout now to that workspace, so a switch back gives the same tabs.
   2. Move the tabs now open to the closed list (Ctrl+Shift+T opens them again).
   3. Open the tabs of the workspace. A folder that is not there opens as any navigation to a folder that is not
      there: the tab shows "not found". The other tabs open normally.
   4. Set the split view, the second pane, the focus and the panes.

   Steps 2 to 4 occur at the start of the next frame (`ui_workspace_frame`), not in the command. The caller of a
   command (the address bar, a menu, the sheet) can use its `Tab` pointer after the command returns.
6. A tab that has unsaved work (the code editor, the video editor) is not a folder tab, so a switch does not touch
   it. A switch waits while a sheet is open or a job runs ("Wait until the job ends.").
7. Commands: `:workspace save <name>`, `:workspace open <name>`, `:workspace delete <name>`,
   `:workspace show` (the Workspaces sheet). The Workspaces sheet lists the workspaces with Open and Delete, and
   has a name field with Save.

## 3. Plugins

### 3.1 The plugin folder and the manifest

1. The plugins folder is `<state folder>\plugins` (the folder of `db_file()`). Each plugin is one folder in it,
   with `plugin.json` and its `.lua` files. Conqueror reads no subfolders of a plugin.
2. `plugin.json` (read with `src/json.c`):

```json
{
  "id": "word-count",
  "name": "Word count",
  "version": "1.0",
  "publisher": "Ana",
  "description": "Counts the words of text files.",
  "commands":   [ { "word": "count", "label": "Count words", "help": "Counts the words.", "script": "count.lua" } ],
  "columns":    [ { "name": "Words", "script": "column.lua", "width": 90 } ],
  "previewers": [ { "extensions": [ "md", "txt" ], "script": "preview.lua" } ],
  "sidebar":    [ { "label": "Projects", "script": "side.lua" } ]
}
```

3. Rules of the manifest: the id has 2 to 32 characters `a-z`, `0-9` and `-`, and it must not be the name of a
   command of Conqueror. A plugin has at most 16 commands, 4 columns, 8 previewers and 4 sidebar sections. A
   script name ends in `.lua`, has no `\`, `/`, `:` or `..`, and the file must be in the plugin folder. A plugin
   with an error does not load. The Plugins sheet shows the error.
4. Limits: `plugin.json` 64 KB, each script 256 KB (`SCRIPT_FILE_MAX`), 32 files, 64 plugins.

### 3.2 The digest, the signature and trust

1. The digest of a plugin is the SHA-256 of a list. The list has one line for each file (`plugin.json`,
   `plugin.sig` is not in it, and each `.lua` file), in the order of the lower-case names:
   `<name lower case>\t<size>\t<SHA-256 hex of the bytes>\n`. A change to any file gives a new digest.
2. Conqueror reads all files of a plugin one time at load and keeps the bytes. A script runs from these bytes,
   so a change after the review never runs. A change in the folder gives a reload.
3. A signed plugin has `plugin.sig`:
   `{ "publisher": "Ana", "key": "<base64 of the 64-byte P-256 public key X|Y>", "signature": "<base64 of the
   64-byte r|s>" }`. The signature is ECDSA P-256 with SHA-256 over the 64 hex digits of the digest. Windows checks
   it with BCrypt (`plat_sig_verify_p256`). `tools/sign_plugin.ps1` makes a key and signs a plugin.
4. The trust state of a plugin:

| State | When | What runs |
|---|---|---|
| Needs review | no trust for this digest | nothing |
| Trusted | the user chose "Trust this version" for this digest | all parts |
| Trusted publisher | the signature is good and the user trusts the key | all parts, also after an update |
| Made here | `:plugin new` made it (as `:rules new`) | all parts |
| Off | the user chose Keep off or Turn off | nothing |
| Bad signature | `plugin.sig` is there and does not match the files | nothing, and the sheet can't trust it |
| Has errors | the manifest has an error | nothing |

5. Tables (migration 15): `plugin_trust (plugin PK, digest, how, updated_at)` with `how` = `version`,
   `publisher`, `created` or `off`; `plugin_publishers (key PK, name, added_at)`; `plugin_accepted (plugin,
   command, digest)` for the dry run.
6. The review sheet shows the manifest in words (what the plugin adds), the signature line, and the text of each
   file, read only. It warns that a plugin is a program. Trust this version approves only the digest that the sheet
   shows. A signed plugin with a good signature also has Trust the publisher. Esc is Keep off. These are the review
   rules of rules files and scripts (`docs/notes/rules.md`, "Safety").

### 3.3 The parts of a plugin

1. **Commands.** Each command is a registry entry `:<id> <word>` with the label and help of the manifest
   (`cmd_register_extra` in `src/cmd.c`, ids from `UC_PLUGIN_BASE`). The palette and the `:` line find them. A
   command runs its script with `conqueror.items` set to the selection. It goes through the stages of a rule run
   (`ui_rules_run_plugin`): the dry run shows before the first run of each digest (a plugin command can change
   files, as a rule with a script). Run accepts the digest. Don't run changes nothing. Each command call of the
   script goes through `ui_cmd_run` in the unattended mode, with the same checks as a script of a rule. The run log
   of the Rules sheet has a row with the file `plugin:<id>`.
2. **Columns.** A trusted plugin column shows in the details view, after the Git column. When a folder listing
   is complete, the script runs one time with all items of the view (5000 at most). It gives the text of each cell
   with `conqueror.put(path, text)`. The result is kept for the listing of the tab. A column script can't run
   commands.
3. **Previewers.** Quick look asks a trusted previewer for a file with an extension of the manifest. The script
   gets the file as its one item and gives `conqueror.put("text", text)`. Quick look shows the text.
4. **Sidebar sections.** The script runs at load and at `:plugin reload`. It gives entries with
   `conqueror.put(label, path)`, in order. The sidebar shows the section with the label of the manifest. A click
   opens the folder.
5. Script additions (`src/script.h`): `conqueror.put(key, value)` (5000 pairs, 1 MB in all), `script_output`, and
   `ScriptStart.no_commands`. With `no_commands`, `conqueror.run` and its wrappers give `false` and "A plugin column,
   previewer or sidebar section can't run commands." The limits of a column, previewer or sidebar run are 2 seconds
   of script time and 32 MB.
6. Commands: `:plugin show`, `:plugin review <id>`, `:plugin off <id>`, `:plugin reload`, `:plugin folder`,
   `:plugin new <id>`.

## 4. Portable mode

1. Portable mode is on when a file `Conqueror.portable` is in the folder of `Conqueror.exe`. The state folder is
   then `<folder of Conqueror.exe>\ConquerorData`.
2. `portable_apply` runs first in `main`, before `db_open`. It sets these variables in the environment of the
   process, so the modules of Conqueror and its helper processes use the portable folder:
   - `CONQUEROR_STATE_DIR` = `<data>` (not when the variable is set already: the tests set it);
   - `CONQUEROR_NET_DIR` = `<data>\net`;
   - `CONQUEROR_PORTABLE` = `1`;
   - `BARE_BEATER` = `0` (Bare keeps its start picture in `%LOCALAPPDATA%\Bare`).
3. The places that write the registry or `%LOCALAPPDATA%`, and what portable mode does:

| Place | Writes | Portable mode |
|---|---|---|
| `src/db.c` `state_dir` (state.db, and all files next to it) | `%LOCALAPPDATA%\Conqueror` | follows `CONQUEROR_STATE_DIR` |
| `src/rules_engine.c`, `src/covers.c`, `src/icons.c`, `src/posters.c`, `src/ui_arc.c`, `src/ui_vedit_export.c`, `src/search_roots.c` | next to state.db | follow it |
| `src/play/opts.c` (ConquerorPlayer) | `%APPDATA%\Conqueror` | follows the inherited `CONQUEROR_STATE_DIR` |
| `src/remote.c`, `remote/src/net/mod.rs` | `%LOCALAPPDATA%\Conqueror\net` | `CONQUEROR_NET_DIR` |
| `remote/src/dl/mod.rs`, `src/remote.c` | `%LOCALAPPDATA%\Conqueror\downloads` | follows `CONQUEROR_STATE_DIR` |
| `remote/src/open.rs` `data_dir` | `%LOCALAPPDATA%\Conqueror\remote` | now follows `CONQUEROR_STATE_DIR` |
| `remote/src/win.rs` `cred_write` | Credential Manager | not used: no password is saved |
| `src/plat/win/fm.c` (default file manager) | `HKCU\Software\Classes`, `HKCU\...\Run`, `HKCU\Software\Conqueror` | refused; Settings shows why |
| `../Bare/src/beater.c` | `%LOCALAPPDATA%\Bare` | `BARE_BEATER=0` |

4. Limits: Windows and the graphics driver keep their own caches (icons, thumbnails, shaders). Programs that a user
   opens from Conqueror use their own folders. Conqueror does not control these.
5. `:portable on` makes `Conqueror.portable` and copies the state now into `ConquerorData` (`VACUUM INTO`), when
   the folder of the program can be written. `:portable off` removes the marker file. Both take effect at the next
   start. Settings > Start-up shows the mode and the state folder.

## 5. Tests

- `tests/test_workspace.c`: save, load, list, replace, delete, names with case, the second pane, a long path.
- `tests/test_plugins.c`: the manifest rules, the digest, a change gives a new digest, trust and Keep off, a
  signature from a key that the test makes (`plat_sig_*`), a bad signature, `conqueror.put`, `no_commands`.
- `tests/test_portable.c`: the detection, the data folder, the environment, and no change when the marker is not
  there.
- A BARE_EVENTS recording of a switch between two workspaces and of the plugin review sheet.
