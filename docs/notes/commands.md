# Commands (src/cmd.c, src/ui_commands.c)

Milestone 7 puts every action of the menus, the toolbar, the dock and the command palette in one command
registry. Each action is a command, and you can type each command in the address bar after a `:`.

## The parts

- `src/cmd.c` (`splorer_core`) keeps the registry. It parses a command line, completes it, checks the arguments
  against their types, makes the help, and puts in the placeholders. It runs nothing, so the tests can use it
  without the UI.
- `src/ui_commands.c` has the table of all commands (`CmdDef`) and `ui_cmd_run`, which does what a command does.
  The menus, the toolbar and Ctrl+K call `ui_cmd(id, tab)` or `ui_cmd_on(id, tab, paths, n)`. Only
  `ui_cmd_run` and `ui_cmd_run_text` run a command.
- `src/ui_cmdline.c` is the `:` dropdown of the address bar, the Ctrl+R history search and the review of several
  commands.
- `src/addr.c` gives `ADDR_COMMAND` for each text that starts with `:`. `addr_build` and `addr_run` refuse it, so
  the old Enter path cannot start a `:` text as a program.

## Add a command

1. Add an id to `UiCmd` in `src/ui_commands.h`.
2. Add one row to the table in `src/ui_commands.c`: name, subcommand (or `NULL`), the label for menus and Ctrl+K,
   the help sentence, the keys, the icon, the flags and the arguments.
3. Add the action to the `switch` of `ui_cmd_run`.
4. Call `ui_cmd(UC_...)` from the menu or button. Do not write the action a second time.

Flags: `CMD_CHANGES_FILES` (the command changes files, and the help says so), `CMD_SELECTION` (with no items
named, it uses the selection), `CMD_NO_PALETTE` (Ctrl+K does not list it, for example `:go <folder>` and
`:help`).

Argument types: `CMD_ARG_TEXT`, `CMD_ARG_PATH` (an item that exists), `CMD_ARG_FOLDER` (a folder that exists),
`CMD_ARG_NAME` (a valid file name), `CMD_ARG_CHOICE` (one word of a list, case does not matter),
`CMD_ARG_NUMBER`, `CMD_ARG_DURATION` (`90`, `1:30`, `1h30m`), `CMD_ARG_URL` and `CMD_ARG_PEER`. A path or folder is relative to
the current folder. An argument with `many` takes all the words that follow it.

## Rules for the command line

- Typing, Tab and the arrow keys never run a command. Only Enter, or Run in the review sheet, runs one.
- Words are separated by spaces. Put a word with a space or a `;` between quotes (`"My Folder"`). There are no
  escapes, so a word cannot contain a quote.
- `;` or a line break separates commands. Two or more commands, or a paste with a line break, open the review
  sheet first. They run one after another and stop at the first error.
- `{sel}` is the selected items (each in quotes when it needs them), `{dir}` is the current folder, and `{clip}`
  is the first line of the clipboard text. A value with a quote is refused. A missing value is an error, and the
  dropdown shows it before Enter.
- `@peer` at the end sends the command to a paired computer (`docs/notes/network-protocol.md`, "Commands"). The
  other computer runs it only if its allowlist for this computer has the command. A rule can not use `@`: it uses
  `:on`. The parser refuses `@` with `CMD_NO_PEERS` in a rule, or with no name after it.
- A command that changes files asks first, as its menu item does.

## All commands

| Command | What it does | Keys | Note |
| --- | --- | --- | --- |
| `:tab new [folders...]` | Opens a new tab here, or a tab for each folder you name. | Ctrl+T |  |
| `:tab close` | Closes the active tab. | Ctrl+W |  |
| `:tab window` | Moves the active tab into a new window. |  |  |
| `:tab reopen` | Opens the tab that you closed last. | Ctrl+Shift+T |  |
| `:go home` | Shows Home. |  |  |
| `:transfer details` | Shows or hides the speed, the time left and the files of the copy or the move that is running. |  |  |
| `:storage [open / show / hide]` | Shows or hides the graph of the used space above the file list. `:storage open` opens the large view. | Ctrl+Shift+U |  |
| `:storage of [folder]` | Opens the storage graph of a folder or a drive in the large view. |  |  |
| `:storage calculate` | Reads the dates of the files again and makes a new estimate of the past. |  |  |
| `:storage track` | Turns a daily record of the size of this folder on or off. |  |  |
| `:storage limit <size>` | Tells you when this folder or drive passes a size, for example `500GB`. `0` removes the limit. |  |  |
| `:storage export [folder]` | Saves the period on the screen as a table (CSV) in a folder. |  |  |
| `:storage clear` | Removes the recorded sizes of all folders and drives. Your limits and notes stay. |  |  |
| `:repos [name]` | Shows your Git repositories on Home, or opens the one you name. |  |  |
| `:repos remove [folder]` | Removes the repository of this folder, or of the folder you name, from Home. Its files stay. |  |  |
| `:go pc` | Shows This PC. |  |  |
| `:go up` | Opens the folder that contains this folder. | Alt+Up |  |
| `:go back` | Goes back one step in the tab's history. | Alt+Left |  |
| `:go forward` | Goes forward one step in the tab's history. | Alt+Right |  |
| `:go <folder>` | Opens the folder you name. |  | not in Ctrl+K |
| `:refresh` | Reads the folder again. | F5 |  |
| `:address` | Selects the address so you can enter a new one. | Ctrl+L |  |
| `:open [items...]` | Opens the selection, or the items you name. | Enter |  |
| `:openwith [file]` | Shows the apps that can open a file. |  |  |
| `:openwith always [file]` | Chooses the app that opens every file of this media type. |  |  |
| `:locate [file]` | Opens the folder of a file, with the file selected. | Ctrl+Enter |  |
| `:code [items...]` | Opens the selection, or this folder, in Visual Studio Code. |  |  |
| `:code locate` | Chooses the Visual Studio Code app to use. |  |  |
| `:terminal [folder]` | Opens a terminal in this folder, or in the folder you name. |  |  |
| `:prompt` | Opens a Command Prompt in this folder. |  |  |
| `:more` | Shows the Windows menu for the selection, or for this folder. | Shift+F10 |  |
| `:clip cut` | Puts the selection on the clipboard, to move it. | Ctrl+X |  |
| `:clip copy` | Puts the selection on the clipboard, to copy it. | Ctrl+C |  |
| `:paste` | Pastes the clipboard into this folder. | Ctrl+V | changes files |
| `:undo` | Undoes the last change to files. | Ctrl+Z | changes files |
| `:new folder` | Makes a new folder here and lets you name it. | Ctrl+Shift+N | changes files |
| `:rename` | Lets you enter a new name for the selection. | F2 | changes files |
| `:delete [items...]` | Moves the selection, or the items you name, to the Recycle Bin. Asks first. | Del | changes files, can run in a rule |
| `:delete permanent [items...]` | Permanently deletes the selection, or the items you name. Asks first. | Shift+Del | changes files, not in Ctrl+K, never in a rule |
| `:group [items...]` | Moves the selection into a new folder. |  | changes files |
| `:move [destination] [items...]` | Moves the selection, or the items you name, to a folder. |  | changes files |
| `:copy [destination] [items...]` | Copies the selection, or the items you name, to a folder. |  | changes files |
| `:pane copy` | Copies the selection into the folder of the other pane. |  | changes files |
| `:pane move` | Moves the selection into the folder of the other pane. |  | changes files |
| `:pane other` | Moves the focus to the pane that had it before. |  |  |
| `:pane next` | Moves the focus to the next pane. Alt+1 to Alt+4 go to a pane. | F6 |  |
| `:pane close` | Closes the pane and its tabs. Ctrl+Shift+T opens the tabs again. | Ctrl+Shift+W |  |
| `:pane tab` | Moves the tab to the other pane. With one pane, it makes a new pane. |  |  |
| `:split` | Opens a second pane at the right. With two or more panes, it puts all tabs into the pane with the focus. | Ctrl+\ |  |
| `:split right` | Opens a pane at the right of this one, with a copy of the tab. | Alt+Shift+Right |  |
| `:split left` | Opens a pane at the left of this one, with a copy of the tab. | Alt+Shift+Left |  |
| `:split down` | Opens a pane below this one, with a copy of the tab. | Alt+Shift+Down |  |
| `:split up` | Opens a pane above this one, with a copy of the tab. | Alt+Shift+Up |  |
| `:select all` | Selects every item. | Ctrl+A |  |
| `:select none` | Clears the selection. |  |  |
| `:path copy [items...]` | Copies the paths of the selection, or of this folder, as text. | Ctrl+Shift+C |  |
| `:path folder` | Copies the path of this folder as text. |  |  |
| `:properties [items...]` | Shows the Windows properties of the selection, or of this folder. | Alt+Enter |  |
| `:properties folder` | Shows the Windows properties of this folder. |  |  |
| `:share` | Shows the Windows share sheet for the selected files. |  |  |
| `:pin add [folder]` | Pins this folder, or the folder you name, to the sidebar. |  |  |
| `:pin remove [folder]` | Removes this folder, or the folder you name, from the sidebar. |  |  |
| `:pin up [folder]` | Moves a pinned folder up in the sidebar. |  | not in Ctrl+K |
| `:pin down [folder]` | Moves a pinned folder down in the sidebar. |  | not in Ctrl+K |
| `:pin replace [folder]` | Replaces a pinned folder in the sidebar with a different folder. |  | not in Ctrl+K |
| `:icon [folders]` | Changes the icon of the selected folders, or this folder, in Conqueror. Opens the Change icon sheet. |  |  |
| `:cover add [songs]` | Shows a picture as the cover of the selected songs, in Conqueror and in its player. Opens a picture dialog. |  |  |
| `:cover remove [songs]` | Removes the cover art that you added to the selected songs. |  |  |
| `:archive zip` | Puts the selection in a new ZIP file after you review it. |  | changes files |
| `:archive 7z` | Puts the selection in a new 7z file after you review it. |  | changes files |
| `:archive compress` | Shows all options for a new archive of the selection. |  | changes files |
| `:archive add` | Adds files to the open ZIP or 7z archive. |  | changes files |
| `:archive extract` | Asks for a destination, then extracts the open archive. |  | changes files |
| `:archive extract-selected` | Extracts the selected entries of the open archive. |  | changes files |
| `:archive test` | Reads every entry of the open archive to find damage. |  |  |
| `:archive rename` | Renames the selected entry of the open archive. |  | changes files, not in Ctrl+K |
| `:archive delete` | Deletes the selected entries of the open archive. Asks first. |  | changes files, not in Ctrl+K |
| `:search here [text...]` | Searches this folder for the text. | Ctrl+F |  |
| `:search everywhere [text...]` | Searches the global search folders for the text. | Ctrl+Shift+F |  |
| `:search contents` | Searches the text inside the files of this folder. |  |  |
| `:search cloud` | Searches inside online-only files too. Asks first. |  |  |
| `:search include [folder]` | Adds this folder, or the folder you name, to global search. |  | not in Ctrl+K |
| `:search exclude [folder]` | Removes this folder, or the folder you name, from global search. |  | not in Ctrl+K |
| `:index pause` | Pauses or resumes the local search index. |  |  |
| `:index rebuild` | Builds the local search index again. |  |  |
| `:index remove` | Removes the local search index and pauses indexing. |  |  |
| `:view details` | Shows the items as rows with columns. |  |  |
| `:view list` | Shows the items as a compact list. |  |  |
| `:view thumbnails` | Shows the items as thumbnails. |  |  |
| `:views folder` | Keeps this view for this folder. |  |  |
| `:views subfolders` | Keeps this view for this folder and its subfolders. |  |  |
| `:views all` | Keeps this view for all folders. |  |  |
| `:views inherit` | Removes the view of this folder, so it uses the view above it. |  |  |
| `:sort name [order] (ascending / descending)` | Sorts the items by name. |  |  |
| `:sort date [order] (ascending / descending)` | Sorts the items by the date they changed. |  |  |
| `:sort type [order] (ascending / descending)` | Sorts the items by type. |  |  |
| `:sort size [order] (ascending / descending)` | Sorts the items by size. |  |  |
| `:sort watched` | Puts the videos you watched last first. |  |  |
| `:sort ascending` | Keeps the sort column and sorts from low to high. |  |  |
| `:sort descending` | Keeps the sort column and sorts from high to low. |  |  |
| `:show preview` | Shows or hides the preview pane. | Alt+P |  |
| `:show sidebar` | Shows or hides the sidebar. |  |  |
| `:sidebar` | Chooses the groups, the tools and the width of the sidebar (Settings > Sidebar). |  |  |
| `:sidebar show <part>` | Brings back a group or a tool, for example `:sidebar show games`. |  |  |
| `:sidebar hide <part>` | Hides a group or a tool. The feature stays. |  |  |
| `:sidebar size <width>` | Sets the width: narrow, medium, wide or extra-wide. |  |  |
| `:sidebar collapse` | Shows only the headers of the groups. |  |  |
| `:sidebar expand` | Shows the rows of all groups. |  |  |
| `:sidebar reset` | Brings back every hidden group and tool. |  |  |
| `:show hidden` | Shows or hides hidden items. |  |  |
| `:show length` | Shows or hides the video Length column. |  |  |
| `:show unfinished` | Shows only the videos you didn't finish, or all items. |  |  |
| `:restore` | Sets whether your tabs open again when Conqueror starts. |  |  |
| `:settings` | Opens Settings. | Ctrl+, |  |
| `:history clear` | Lets you clear recent locations, searches, closed tabs and commands. |  |  |
| `:sizes calculate` | Calculates the sizes of the selected folders. |  |  |
| `:sizes recalculate` | Calculates the sizes of the selected folders again. |  |  |
| `:sizes auto` | Sets whether folder sizes are calculated automatically. |  |  |
| `:sizes decimal` | Shows sizes with 1 KB as 1,000 bytes. |  |  |
| `:sizes binary` | Shows sizes with 1 KB as 1,024 bytes, as File Explorer does. |  |  |
| `:appearance liquid` | Uses the Liquid appearance. |  |  |
| `:appearance normal` | Uses the Normal appearance, which looks like File Explorer. |  |  |
| `:appearance use <theme>` | Uses a theme by its name. |  |  |
| `:appearance back` | Uses the appearance or theme from before the last change. |  |  |
| `:appearance save <name>` | Saves the appearance with your changes as a theme. |  |  |
| `:appearance import <file>` | Checks a theme file, copies it to your themes and uses it. |  |  |
| `:appearance export` | Writes the theme in use as a file in Downloads. |  |  |
| `:appearance try [file]` | Uses a theme file where it is and reads it again after each change. |  |  |
| `:appearance folder` | Opens the folder with your themes. |  |  |
| `:theme dark` | Uses the dark theme. |  |  |
| `:theme light` | Uses the light theme. |  |  |
| `:theme system` | Uses the theme of Windows. |  |  |
| `:glass clear` | Makes the glass clear. |  |  |
| `:glass frosted` | Makes the glass frosted. |  |  |
| `:icon graphite` | Shows the graphite app icon. |  |  |
| `:icon amber` | Shows the amber app icon. |  |  |
| `:icon teal` | Shows the teal app icon. |  |  |
| `:play [player] (mpv / vlc)` | Plays the selected video from where you stopped, in mpv or VLC. |  |  |
| `:play over` | Plays the selected video from the start. |  |  |
| `:private` | Sets whether new videos are kept out of Continue watching. |  |  |
| `:player mpv` | Plays videos in mpv. |  |  |
| `:player vlc` | Plays videos in VLC. |  |  |
| `:player locate` | Chooses the mpv app to use. |  |  |
| `:watched mark` | Marks the selected videos as watched. |  |  |
| `:watched clear` | Clears the watch progress of the selected videos. |  |  |
| `:run <rule>` | Runs the rule that you name now. It shows the dry run first when the rule needs it. |  | changes files, not in Ctrl+K |
| `:rules show` | Opens the Rules sheet. |  |  |
| `:rules log` | Opens the Rules sheet on the Run log. |  |  |
| `:rules pause` | Pauses all rules. Their events aren't kept. |  |  |
| `:rules resume` | Lets the rules run again. |  |  |
| `:rules reload` | Reads the rules folder again. |  |  |
| `:rules folder` | Opens the rules folder in a new tab. |  |  |
| `:rules new` | Makes `new-rule.yaml` from a short example and opens its folder. |  | changes files |
| `:notify <text>` | Shows the text as a message. |  | can run in a rule, not in Ctrl+K |
| `:coder [file]` | Opens the editor, or opens the file that you name in it. |  |  |
| `:coder save` | Saves the document. | Ctrl+S | editor keys |
| `:coder close` | Closes the document. Asks first if the document has changes. | Ctrl+W | editor keys |
| `:coder next` | Shows the next document. | Ctrl+PgDn | editor keys |
| `:coder previous` | Shows the previous document. | Ctrl+PgUp | editor keys |
| `:coder find` | Opens the find bar of the document. | Ctrl+F | editor keys |
| `:coder replace` | Opens the replace bar of the document. | Ctrl+H | editor keys |
| `:coder goto [line]` | Moves to the line that you name, or opens the bar for a line number. | Ctrl+G | editor keys |
| `:coder symbol` | Shows the symbols of the document. | Ctrl+Shift+O | editor keys |
| `:coder folder [folder]` | Searches the text of the files in a folder (the panel). Its Replace all goes through a review sheet. | Ctrl+Shift+F | editor keys |
| `:coder wrap` | Turns word wrap on or off. | Alt+Z | editor keys |
| `:coder minimap` | Shows or hides the minimap. |  |  |
| `:coder changes` | Shows or hides the marks on added and changed lines. |  |  |
| `:coder next-change` | Goes to the next added or changed line. | Alt+F5 | editor keys |
| `:coder previous-change` | Goes to the added or changed line before this one. | Alt+Shift+F5 | editor keys |
| `:coder hex` | Shows the bytes of the file. |  |  |
| `:coder encoding [encoding]` | Sets the encoding that the next save uses: utf-8, utf-8-bom, utf-16le, utf-16be or ansi. Without a word, it opens the menu. The text does not change until you save. |  |  |
| `:coder reopen [encoding]` | Reads the file again with the encoding that you name. It works only when the document has no changes. Without a word, it opens the menu. |  |  |
| `:coder eol [eol]` | Sets the line endings that the next save uses: crlf, lf or cr. Without a word, it opens the menu. |  |  |
| `:coder reload` | Shows the text of the file on disk. It is one undo step: Ctrl+Z gives back your text. |  |  |
| `:coder compare` | Opens a read-only "Compare: {name}" document with the differences between the file on disk (`-` lines) and the editor (`+` lines). |  |  |
| `:edit [video]` | Opens the video in the video editor. Without a video, it opens the selected video, or shows the editor. |  |  |
| `:edit add [videos...]` | Adds the videos (or the selection) at the end of the timeline. |  |  |
| `:edit split` | Splits the clip at the playhead. | S | video editor keys |
| `:edit start` | Removes the part of the clip before the playhead. | I | video editor keys |
| `:edit end` | Removes the part of the clip after the playhead. | O | video editor keys |
| `:edit cut` | Removes the selected clip and keeps it for Paste. | Ctrl+X | video editor keys |
| `:edit copy` | Keeps a copy of the selected clip for Paste. | Ctrl+C | video editor keys |
| `:edit paste` | Puts the kept clip at the playhead. | Ctrl+V | video editor keys |
| `:edit delete` | Removes the selected clip from the timeline. The file doesn't change. | Delete | video editor keys |
| `:edit undo` | Undoes the last change to the timeline. | Ctrl+Z | video editor keys |
| `:edit redo` | Does the undone change again. | Ctrl+Y | video editor keys |
| `:edit play` | Plays the edit from the playhead, or pauses it. | Space | video editor keys |
| `:edit keyframes` | Sets whether each cut moves to a keyframe. | K | video editor keys |
| `:edit zoom <in / out / fit>` | Shows more or less time in the timeline. | +, -, 0 | video editor keys |
| `:edit filters` | Shows or hides the filters. | F | video editor keys |
| `:edit crop [shape, or width height left top]` | Crops the picture to a shape (`16:9`) or a rectangle. Without a value, removes the crop. |  |  |
| `:edit rotate [0 / 90 / 180 / 270]` | Turns the picture clockwise. Without a value, it shows the filters. |  |  |
| `:edit speed [number]` | Sets the speed, from 0.25 to 4. Without a value, it shows the filters. |  |  |
| `:edit color [brightness contrast saturation]` | Sets the brightness (-1 to 1), the contrast (0.5 to 2) and the saturation (0 to 3). Without values, it shows the filters. |  |  |
| `:edit gain [dB]` | Makes the sound louder or quieter, from -30 to 30 dB. Without a value, it shows the filters. |  |  |
| `:edit fade [in out]` | Sets the seconds of the fade at the start and at the end, from 0 to 10. Without values, it shows the filters. |  |  |
| `:edit reset` | Removes all filters. |  |  |
| `:edit export` | Shows the export options and makes a new video file. The export runs in the background, and up to 8 exports wait. The original file does not change, except with "Replace the original": then the original goes to the Recycle Bin, and Undo puts it back. | Ctrl+E | video editor keys, changes files |
| `:edit close` | Closes the edit. Asks first if the edit has changes. | Ctrl+W | video editor keys |
| `:edit stop [all]` | Stops the running export and removes its temporary files. With "all", queued exports stop too. Without an export, it shows "No export is running.". |  |  |
| `:edit save` | Saves the edit as a project (`.cqedit`), so you can go on later. | Ctrl+S | video editor keys |
| `:edit saveas` | Saves the edit as a new project file. | Ctrl+Shift+S | video editor keys |
| `:edit restore` | Opens the edit that was not saved when Conqueror closed. |  |  |
| `:edit select [all / none]` | Selects all clips, or none. | Ctrl+A | video editor keys |
| `:edit move <left / right>` | Moves the selected clips one place. | Ctrl+Shift+Left, Ctrl+Shift+Right | video editor keys |
| `:edit step [frames]` | Moves the playhead by exact frames. A negative number goes back. | `.` and `,` | video editor keys |
| `:edit flip` | Changes left and right, or top and bottom. |  |  |
| `:edit mute` | Removes the sound of the selected clips, or puts it back. |  |  |
| `:edit reverse` | Plays the selected clips from the end to the start. |  |  |
| `:edit steady` | Removes the shake of the camera from the selected clips. |  |  |
| `:edit loudness` | Measures the sound and makes the clips equally loud. |  |  |
| `:edit transition` | Sets the change between two clips, and its seconds. |  |  |
| `:edit music [file]` | Puts music below the video. |  |  |
| `:edit picture [file]` | Puts a picture, such as a logo, on top of the video. |  |  |
| `:edit title [text]` | Puts text on the video at the playhead. | T | video editor keys |
| `:edit marker` | Adds or removes a marker at the playhead, or goes to the next one. | M | video editor keys |
| `:edit frame` | Saves the picture at the playhead as a PNG file. |  | changes files |
| `:net` | Shows your network identity and who can see you. The first time, sets up the network. |  |  |
| `:net lock` | Locks your network identity until you enter the password. |  |  |
| `:net recovery` | Saves a recovery file for your network identity in Documents. Asks for the password first. |  |  |
| `:net restore` | Restores your network identity from a recovery file and its code, with a new password. |  |  |
| `:net reset` | Removes your network identity. Your contacts must pair again. Asks first. |  |  |
| `:net forget <computer>` | Removes a computer from your contacts. To send to it again, pair again. Asks for the password first. |  |  |
| `:send <computer> [files...]` | Sends the selection, or the files you name, to a paired computer on the Conqueror network. It can accept or decline. |  | `docs/notes/network-protocol.md` |
| `:net share` | Shares this folder with paired computers and guests. You choose who can read it and who can change it. |  | `docs/notes/network-protocol.md` |
| `:net join [computer] [code...]` | Opens a share of another computer with the guest code that its owner gave you. |  |  |
| `:net add [address]` | Finds a Conqueror computer by its address when discovery can't reach it, for example on Tailscale or ZeroTier. |  |  |
| `:on <computer> <command...>` | Sends a command to a paired computer. It runs only if you've allowed this PC to run it there. "command @computer" does the same. |  | rules can run it |
| `:download [link] [folder]` | Adds a download, or shows the Add sheet. |  | rules can run it |
| `:download ui` | Shows the Downloads tab. |  |  |
| `:download pause` | Pauses all downloads. |  | rules can run it |
| `:download resume` | Starts all paused downloads again. |  | rules can run it |
| `:download limit <speed>` | Sets the download speed limit, for example 2M or 0 for no limit. |  | rules can run it |
| `:compare [folder] [other]` | Compares two folders and shows what a sync copies and deletes. With one folder, it compares this folder with it. With no folder, it compares this pane with the other pane. |  | tool view |
| `:duplicates [folder]` | Finds the files with the same content in this folder, or in the folder you name. |  | tool view |
| `:diskmap [folder]` | Shows the items of this folder, or of the folder you name, as rectangles with an area for each size. |  | tool view |
| `:tag <tags...>` | Adds the tags to the selection. Put commas between two or more tags. |  | rules can run it |
| `:untag <tags...>` | Removes the tags from the selection. "all" removes all the tags. |  | rules can run it |
| `:label <color> [items...]` | Gives the items, or the selection, a color label (red, orange, yellow, green, blue, purple, gray). "none" removes the label. |  | rules can run it |
| `:filter [text...]` | Shows only the items of this folder that match the text, as in search. With no text, it opens the filter bar. | Ctrl+I |  |
| `:filter clear` | Removes the folder filter. |  |  |
| `:smart save <name...>` | Puts the search of the tab in the sidebar as a smart folder. |  |  |
| `:smart open <name...>` | Opens the folder of the smart folder and runs its search. |  |  |
| `:smart remove <name...>` | Removes the smart folder from the sidebar. |  |  |
| `:fm on [all]` | Folders on the desktop and in other apps open in Conqueror. Use "all" for every user of this PC, which needs an administrator. |  |  |
| `:fm off [all]` | Gives folder opens back to File Explorer, with the values from before ":fm on". |  |  |
| `:explorer [folder]` | Opens this folder, or the folder you name, in File Explorer. |  |  |
| `:look [item]` | Shows the item in a large preview (Quick look). Space or Esc closes it. The arrow keys go to the next item. | Space |  |
| `:meta [field] [value...]` | Opens the sheet for the details of a picture (EXIF) or the tags of a sound file (ID3). With a field and a value, it sets the field of the selected files. With a field and no value, it clears the field. |  |  |
| `:image convert [format] [size] [quality]` | Makes a copy of the selected pictures in jpg, png, bmp, tiff or gif. The size can be 50%, 1920x1080, 800, 800x or x600. With no words, it opens the convert sheet. |  |  |
| `:image resize [size] [quality]` | Makes a smaller copy of the selected pictures in the same format. With no words, it opens the resize sheet. |  |  |
| `:term [state] (open / close)` | Opens or closes the terminal at the bottom of the window. The terminal starts in the folder of the tab. | Ctrl+` |  |
| `:hash [file]` | Shows the MD5, SHA-1 and SHA-256 hashes of a file. Paste a hash to compare it with the file. |  |  |
| `:inuse [file]` | Shows the apps that have a file open, with Switch to and Close. Close asks first. |  |  |
| `:versions [item]` | Shows the earlier versions of a file or folder from restore points and File History, with Open, Copy to and Restore. With no item, shows the versions of the tab's folder. Ctrl+Z undoes a restore. |  | tool view |
| `:recycle [folder]` | Shows the items in the Recycle Bin with their original folder and delete date. With a folder, shows only the items deleted from it. The sidebar has a Recycle Bin row for it. |  | tool view |
| `:recycle restore` | Puts the selected items of the Recycle Bin view back in their original folders. Ctrl+Z undoes it. |  |  |
| `:recycle delete` | Permanently deletes the selected items of the Recycle Bin view. Asks first. |  |  |
| `:recycle empty` | Permanently deletes all the items that the Recycle Bin view shows. Asks first. |  |  |
| `:keep [items]` | Keeps the selected files of a cloud folder, such as OneDrive, on this PC. |  |  |
| `:free [items]` | Removes the local copy of the selected files of a cloud folder. They stay online. |  |  |
| `:workspace save [name...]` | Saves the open tabs, the split view and the panes as a workspace. With no name, it opens the Workspaces sheet. |  |  |
| `:workspace open [name...]` | Saves the workspace that is open, then opens the tabs of the workspace you name. Ctrl+Shift+T opens the tabs of before. |  |  |
| `:workspace delete <name...>` | Deletes a saved workspace. Its folders and files don't change. |  |  |
| `:workspace show` | Shows the Workspaces sheet, with Open, Delete and Save. |  |  |
| `:plugin show` | Shows the plugins and their state, with Review and Turn off. |  |  |
| `:plugin review [plugin]` | Shows what a plugin adds and its files, with Trust this version, Trust the publisher and Keep off. With no name, it shows the first plugin that needs a review. |  |  |
| `:plugin off <plugin>` | Turns off a plugin until you review it again. |  |  |
| `:plugin reload` | Reads the plugin folder again. A change in the folder also reads it again. |  |  |
| `:plugin folder` | Opens the plugin folder in a new tab. |  |  |
| `:plugin new [plugin]` | Makes a sample plugin with a command, a column, a previewer and a sidebar section. |  |  |
| `:<plugin> <word> [items]` | A command of a plugin that you trust. It runs with the dry run, the checks and the run log of a rule. |  | plugin |
| `:portable [state] (on / off)` | Keeps the state in the folder of the program, and writes nothing to the registry or to %LOCALAPPDATA%. It takes effect at the next start. |  |  |
| `:help [command]` | Shows the commands, or the help of one command. |  | not in Ctrl+K |

"Editor keys": the key acts only while the Editor tab is shown or an editor has the focus. In all other states,
the key keeps its other meaning (for example, Ctrl+W closes a tab). `docs/notes/code-editor.md` tells how the
editor works.

"Video editor keys": the key acts only while the Video editor tab shows and no text field has the focus. In all
other states, the key keeps its other meaning. The keys Left and Right (one frame, or one keyframe when "Cut on
keyframes" is on), Shift+Left and Shift+Right (one second), Home, End, Ctrl+Left and Ctrl+Right (the clip before or
after) move the playhead only. `docs/plans/m13-video-edit.md` (section 2.9) tells how the video editor works.

"Plugin": the commands of plugins have ids from `UC_PLUGIN_BASE` and come from `cmd_register_extra` in `src/cmd.c`.
They are only there while the plugin is trusted. `docs/plans/m14-workspaces.md` (section 3) tells how plugins work.

"Tool view": the tool shows in place of the folder view of the tab, and the tab keeps its folder. Esc closes the
tool, and F5 runs it again. `docs/plans/m14-compare.md` tells how the tools work.

## Commands in rules

A rule (see `docs/notes/rules.md`) can run only the commands that have the flag `CMD_IN_RULES`: `move`, `copy`,
`delete` (to the Recycle Bin only), `tab new` and `notify`. A rule never runs `delete permanent`. The rule file is
checked when Conqueror reads it, and the command is checked again when the rule runs. When a rule runs, a
command gets its items from the rule and never from the selection.
