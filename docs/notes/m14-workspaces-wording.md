# Workspaces, plugins and portable mode wording (milestone 14)

Use these strings in Normal and Liquid. Replace `{name}`, `{n}`, `{id}`, `{word}`, `{label}`, `{publisher}`,
`{folder}`, `{why}` and `{error}` with the value shown in the interface. Sentence case, plain words, no exclamation
marks. The design is in `docs/plans/m14-workspaces.md`. Use each string exactly as it is written here.

The rules for all areas are in `docs/notes/product-voice.md`.

## Workspaces

| Where | Text |
| --- | --- |
| Sheet, title | `Workspaces` |
| Sheet, help | `A workspace keeps your tabs, the split view and the panes. Open one to go back to them.` |
| Sheet, empty | `You have no workspaces. Enter a name and choose Save.` |
| Row, detail | `{n} tab` · `{n} tabs` · `Saved just now` · `Saved {n} min ago` · `Saved {n} h ago` · `Saved {n} days ago` |
| Row, the open one | `Open now` |
| Row, buttons | `Open` · `Delete` (tooltip) |
| Row, confirm | `Delete it?` · `Delete` · `Keep` |
| Name field | `Workspace name` · `Save` · `Close` |
| Saved | `Saved the workspace "{name}".` |
| Saved again | `Saved the workspace "{name}" again.` |
| Opened | `Opened the workspace "{name}". Ctrl+Shift+T reopens your earlier tabs.` |
| Deleted | `Deleted the workspace "{name}". Its folders didn't change.` |
| Not found | `There is no workspace "{name}".` |
| Bad name | `A workspace name has 1 to 60 characters.` |
| Delete with no name | `Name the workspace to delete.` |
| Busy | `Wait until the job ends. Then open the workspace.` |
| Save failed | `Couldn't save the workspace.` |

## Plugins

| Where | Text |
| --- | --- |
| Toast at load | `A plugin needs a review before it runs.` · `{n} plugins need a review before they run.` · button `Review` |
| Reload | `Read 1 plugin.` · `Read {n} plugins.` |
| Sheet, title | `Plugins` |
| Sheet, help | `A plugin adds commands, columns, previews and sidebar sections. It runs only after you review it.` |
| Sheet, empty | `You have no plugins. Put a plugin in the plugin folder, or choose Make a sample.` |
| Sheet, buttons | `Open the folder` · `Make a sample` · `Reload` · `Close` · row `Review` · row `Turn off` |
| State words | `Needs review` · `Trusted` · `Trusted publisher` · `Made here` · `Off` · `Bad signature` · `Has errors` |
| State help | `It doesn't run until you review it.` · `You trust this version.` · `You trust its publisher.` · `You made it here.` · `It is off.` |
| Review, title | `Review the plugin "{name}"` |
| Review, facts | `:{id} · version {version} · from {publisher}` |
| Review, warning | `A plugin is a program. It can read your files, and its commands can change them. Trust it only when you know where it comes from.` |
| Review, not signed | `It isn't signed, so Conqueror can't tell who made it.` |
| Review, signed | `Signed by {publisher}. The signature matches the files.` · `..., and you trust this publisher.` |
| Review, bad signature | `The signature does not match the files. Do not use this plugin.` |
| Review, adds | `It adds:` · `The command :{id} {word}, "{label}". It can change files, so a dry run shows before its first run.` · `The column "{label}" in the details view. It reads the items of the folder.` · `A preview in Quick look for .{ext} files.` · `The sidebar section "{label}".` · `Nothing.` |
| Review, files | `Its files:` · `{file} ({n} bytes)` · `The first 64 KB show here. Open the folder to read all of the file.` |
| Review, changed | `The files changed while this sheet was open. Close it and review the plugin again.` |
| Review, buttons | `Trust this version` · `Trust the publisher` · `Keep off` (Esc) · `Close` |
| Trusted | `The plugin "{name}" is on.` |
| Publisher trusted | `You trust the publisher {publisher}. The plugin "{name}" is on.` |
| Kept off | `The plugin "{name}" stays off.` |
| Turned off | `Turned off the plugin "{name}". Review it to turn it on again.` |
| Trust failed | `Couldn't save your trust in the plugin "{name}".` |
| Not trusted | `This plugin isn't trusted. Review it first.` |
| No plugin | `There is no plugin "{id}".` · `No plugin needs a review.` · `There is no plugin folder.` |
| Sample made | `Created the plugin "{id}". Change its files, then choose Review.` |
| Sample error | `Created the plugin "{id}", but it has an error. Show the plugins to see it.` |
| Dry run, title | `Check what this plugin command does` |
| Dry run, head | `Plugin command "{label}" will:` |
| Dry run, foot | `If you choose Don't run, nothing changes.` |
| Don't run | `Plugin command "{label}" didn't run. Nothing was changed.` |
| Changed before the run | `The plugin changed. Run the command again.` · `Plugin command "{label}" can't run: the plugin changed or isn't trusted.` |
| Busy | `A run is in progress. Wait until it finishes.` |
| No automation | `Automation can't start, so plugin commands can't run.` |
| Column header, tooltip | `From the plugin "{name}".` · `The plugin "{name}" didn't fill this column: {error}` |
| Quick look | `The plugin "{name}" makes the preview.` · `Preview from the plugin "{name}"` · `The plugin "{name}" couldn't make a preview. {error}` · `The script gave no text.` |
| Sidebar, tooltip | `{folder} (from a plugin)` |
| Script refusal | `A plugin column, previewer or sidebar section can't run commands.` |

## Portable mode

| Where | Text |
| --- | --- |
| Settings, heading | `Portable mode` |
| Settings, switch | `Keep your data next to the app` |
| Settings, help (off) | `Keeps your data next to the app, for a USB drive, and writes nothing to the registry or %LOCALAPPDATA%.` |
| Settings, help (on) | `Your data is in {folder}, and nothing goes to the registry or %LOCALAPPDATA%.` |
| Settings, help (change waits) | `Portable mode starts the next time you open Conqueror.` · `Portable mode stops the next time you open Conqueror.` |
| `:portable` | `Portable mode is on. Your data is in {folder}.` · `Portable mode stops at the next start.` · `Portable mode starts at the next start.` · `Portable mode is off. Enter :portable on to keep your data next to the app.` |
| On | `Portable mode starts at the next start. Your data was copied to {folder}.` |
| Off | `Portable mode stops at the next start. The files in ConquerorData don't change.` |
| Already | `Portable mode is already on.` · `Portable mode is already on.` |
| Wrong word | `Enter :portable on or :portable off.` |
| Default file manager | `Not available in portable mode` · `Portable mode writes nothing to the registry, so folders from other apps can't open here.` |
| Default file manager, toast | `You can't change the default file manager in portable mode, which writes nothing to the registry.` |
