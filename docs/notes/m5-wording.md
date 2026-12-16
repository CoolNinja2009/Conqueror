# Archive manager and folder sizes wording

Use these strings in Normal and Liquid. Replace `{archive}`, `{name}`, `{entry}`, `{destination}`, `{output}`,
`{format}`, `{count}`, `{size}`, `{bytes}`, `{files}`, `{folders}`, `{duration}`, `{when}`, `{reason}`, `{option}`
and `{verb}` with the value shown in the interface. Quote item and file names. Use the singular form for one entry
or folder and the plural form for more than one. Sentence case, plain words, no exclamation marks. Say what to do
next when something fails. Conflict sheets, transfer-panel failure rows and Undo reuse
`docs/notes/file-ops-wording.md`; drag/drop, rename and split-view strings reuse `docs/notes/m3-wording.md`.

## Archive manager

### Commands and quick actions

| Where it appears | Text |
| --- | --- |
| Command bar, context menu, command palette: compress with default ZIP settings | `Quick ZIP` |
| Palette description for Quick ZIP | `Compress the selected items into a ZIP file in this folder.` |
| Command bar, context menu, command palette: compress with default 7z settings | `Quick 7z` |
| Palette description for Quick 7z | `Compress the selected items into a 7z file in this folder.` |
| Command bar, context menu, command palette: custom compression | `Compress…` |
| Palette description for Compress… | `Choose the format, preset and options for a new archive.` |
| Archive tab actions: all entries | `Extract all…` |
| Archive tab actions: selected entries | `Extract selected…` |
| Archive tab actions: check the archive | `Test integrity` |
| Archive tab actions: add files | `Add files…` |
| Archive tab actions: rename an entry | `Rename` |
| Archive tab actions: delete entries | `Delete` |
| Archive tab empty selection hint | `Select an entry to extract, rename or delete.` |
| Copy the completed archive | `Copy archive` |
| Copy the completed archive's path | `Copy archive path` |

The suggested output name for Quick ZIP and Quick 7z is the selected item's name, or the current folder's name
when several items are selected, plus the format's extension. If that name is already taken in the destination,
add ` (2)`, ` (3)` and so on. Quick actions show the review sheet below before starting.

### Quick ZIP and Quick 7z sheets

| Where it appears | Title | Body | Buttons |
| --- | --- | --- | --- |
| Quick ZIP review | `Quick ZIP` | `Compress {count} items into {output} in {destination}.` | Compress, Cancel |
| Quick 7z review | `Quick 7z` | `Compress {count} items into {output} in {destination}.` | Compress, Cancel |

Both sheets show these rows before the buttons:

| Row label | Value |
| --- | --- |
| `Destination` | `{destination}` |
| `Output name` | `{output}` |
| `Format` | `ZIP` for Quick ZIP; `7z` for Quick 7z |
| `Source items` | `1 item` or `{count} items` |
| `Estimated memory` | `{size}` |

`Estimated memory` is the amount compression is expected to use at the default preset. Choose `Cancel` or press
Esc to start nothing. If the output name is taken, use the `Archive already exists` question below.

### Compress… sheet

| Where it appears | Title | Body | Buttons |
| --- | --- | --- | --- |
| Compress… sheet | `Compress {count} items` | `Choose how to compress the selected items.` | Compress, Cancel |

Fields:

| Control | Label | Default or choices | Help and behavior |
| --- | --- | --- | --- |
| Output name | `Output name` | `{name}` with the format's extension added when missing | `The file name for the new archive. The extension is added from the chosen format if you leave it off.` |
| Destination | `Destination` | the current folder | `Where the new archive is saved.` The button next to it says `Change folder…` and opens a folder picker. |
| Format | `Format` | `ZIP`, `7z`, `tar.gz` | `ZIP opens in Windows and most apps. 7z is smaller and can hide file names. tar.gz is for Unix-style archives and can be created and extracted, not edited in place.` |
| Preset | `Preset` | `Store`, `Fast`, `Normal`, `Ultra` | `Store doesn't compress. Fast is quicker; Ultra takes longer and can use more memory.` |
| Method | `Method` | `Auto` and the methods the chosen format supports | `Auto uses the best method for the format and preset. Choose a method only when you need a particular one.` Shown when the format has a choice. |
| Dictionary | `Dictionary` | `Auto`, `1 MB`, `16 MB`, `64 MB`, `256 MB`, `512 MB` (ZIP with PPMd stops at `256 MB`) | `How much data the compressor looks at while compressing. Larger sizes can give smaller archives and use more memory.` Shown when the format and method support it. |
| Thread limit | `Thread limit` | `Auto` | `How many processor threads compression may use. Auto uses the available processors.` |
| Solid mode | `Solid mode` | `On`, `Off`; default `On` for 7z | `Solid mode compresses files together for a smaller archive. Extracting one file then takes longer. 7z only.` |
| Split volumes | `Split volumes` | `None`, `5 MB`, `10 MB`, `25 MB`, `50 MB`, `100 MB`, `Other…` | `Splits the archive into parts named {name}.001, {name}.002 and so on. Choose a size or None.` With Other… show the field `Volume size` and the helper `Enter a size such as 20 MB.` |
| Encryption | `Encryption` | `None`, `AES-256` | `Encrypt the archive with a password. AES-256 is available for 7z and ZIP.` For tar.gz the field explains `tar.gz doesn't support encryption. Choose 7z or ZIP to add a password.` |
| Password | `Password` | empty, shown when Encryption is AES-256 | `Enter the password used to open the archive.` Input is masked. |
| Confirm password | `Confirm password` | empty, shown when Encryption is AES-256 | `Enter the same password again.` Input is masked. |
| Encrypt file names | `Encrypt file names` | `Off` or `On`; shown for 7z | `Hide file and folder names until the correct password is entered. Only 7z supports this.` For ZIP the field explains `File names in ZIP archives stay visible. Choose 7z to hide them.` |
| Save preset | `Save preset…` | beside Preset | `Save these options as a preset for next time. Passwords aren't saved in presets.` |

Summary rows shown below the fields and updated as fields change:

| Row label | Value |
| --- | --- |
| `Destination` | `{destination}` |
| `Output name` | `{output}` |
| `Format` | `ZIP`, `7z` or `tar.gz` |
| `Source items` | `1 item` or `{count} items` |
| `Estimated memory` | `{size}` |

When Format is `ZIP` and Encryption is `AES-256`, show this note in the sheet, labelled `Compatibility`:

`Encrypted ZIP files need a tool that supports AES-256, such as 7-Zip or WinZip. Windows' built-in zip support may not open them. Choose 7z if the recipient may not have a compatible tool.`

When Format is `tar.gz`, show one note under the format:

`tar.gz archives can be created and extracted here. They can't be edited in place or encrypted. Choose 7z or ZIP if you need those options.`

Sheet validation and failure messages:

| When | Title | Body | Buttons |
| --- | --- | --- | --- |
| Output name is empty | `Name required` | `Enter a name for the archive.` | Keep editing |
| Output name is refused by Windows | `Name not allowed` | Use the matching Name not allowed row from `docs/notes/file-ops-wording.md`. | Keep editing |
| Encryption is on and Password is empty | `Password required` | `Turn off Encryption or enter a password.` | Keep editing |
| Password and Confirm password differ | `Passwords don't match` | `Enter the same password in both fields.` | Keep editing |
| An option is not supported by the format | `Option not available` | `{option} isn't available for {format}. Choose another value or format.` | Keep editing |
| Output name is already taken | `Archive already exists` | `{destination} already has {output}. Choose another name, or replace it. The new archive is checked before the old one is replaced.` | Replace, Cancel |
| Destination is missing or can't be written | `Choose another destination` | `{destination} isn't available or you can't write there. Pick another folder, then try again.` | Change folder, Cancel |
| Not enough free space | `Not enough space` | `There isn't enough free space in {destination} for {output}. Free some space or choose another folder, then try again.` | Retry, Cancel |
| A selected item moved or changed before compression started | `Some items changed` | `{name} moved or changed before compression started. Refresh the folder and select the items again.` | Refresh, Cancel |

Method choices: ZIP has `Deflate`, `Deflate64`, `BZip2`, `LZMA` and `PPMd`; 7z has `LZMA2`, `LZMA`, `PPMd` and
`BZip2`; tar.gz has no Method row. Dictionary shows for LZMA2, LZMA and PPMd (for PPMd it sets the model memory),
and for 7z with Auto. With Preset `Store`, the Method chips are dimmed with the tooltip `Store doesn't compress, so
it uses no method. Choose another preset to pick a method.`, and the Dictionary chips with `Store doesn't compress,
so it uses no dictionary. Choose another preset to set one.`

`Save preset…` asks first, below the Preset row: `Save these options as a preset for next time. Passwords aren't
saved in presets.` When a preset is saved already, the text adds `They replace the saved preset.` after the first
sentence. The buttons are `Save preset` and `Cancel`. After a save, the toast says `Preset saved. Compress… opens
with these options next time.` Compress… opens with the saved preset; Quick ZIP and Quick 7z don't use it.

Not enough space comes from the job in the transfer panel, not from the sheet. Some items changed compares each
selected item with its state when the sheet opened: a file that is gone or has another size or time, and a folder
that is gone. Refresh reloads the folder and closes the sheet.

Passwords are never saved in presets. A saved preset stores the format, preset, method, dictionary, thread limit,
solid mode, split-volume size, encryption choice and file-name encryption choice; Password and Confirm password
are blank each time a preset is loaded.

### Extract sheet

| Where it appears | Title | Body | Field and buttons |
| --- | --- | --- | --- |
| Extract all… | `Extract all` | `Extract all {count} entries from {archive}.` | `Destination` (the archive's folder plus its name without the extension); Change folder…, Extract, Cancel |
| Extract selected… | `Extract selected` | `Extract {count} selected items from {archive}.` (`Extract 1 selected item from {archive}.`) | The same |
| Help under the field | | `Entries are extracted into this folder. It is made if it doesn't exist. You choose what happens to names that are already there.` | |
| The destination can't be used | | `{destination} isn't available or you can't write there. Pick another folder, then try again.` | |

Extract selected writes the selected items without the folders above them in the archive. Selecting `docs` in
`sample.zip\src` makes `{destination}\docs`, not `{destination}\src\docs`.

### Drag out of an archive

Selected entries drag out of an archive tab like files. A drop on a folder in Conqueror extracts them there, the
same as Extract selected. A drop on another app or Explorer extracts them to a temporary folder when that app asks
for the files, then gives it those files. The drag always copies.

| When | Text |
| --- | --- |
| The pointer is over the archive tab itself, or over another archive | Drop label: `Extract the entries first` |
| A drop on a folder inside an archive | Toast: `Extract the entries to a folder first, then add them to the archive.` |
| Encrypted entries and no password given yet | Toast: `These entries need the archive's password. Use Extract selected, then drag the files.` |

### Archive tab states and unavailable commands

| When | Title | Body | Buttons |
| --- | --- | --- | --- |
| ConquerorArc.exe or 7z.dll is missing | `Archive engine missing` | `The 7-Zip engine isn't installed with this copy of Conqueror. Install Conqueror again, then try again.` | Retry, Close |
| The worker stopped while it listed the archive | `Can't open this archive` | `7-Zip stopped while reading {archive}. Try again.` | Retry, Close |
| The address goes to a folder that the archive doesn't have | `This folder isn't in the archive` | `It may have been renamed or deleted in {archive}.` | Go up, Close |
| A disk-only command from the palette in an archive tab | (toast) | `This action isn't available in archives. Extract the files first.` | |

Close goes to the archive's folder and selects the archive. The per-entry reason for a link entry is
`skipped because links aren't extracted`.

### Password prompt and wrong password

| Where it appears | Title | Body | Field and buttons |
| --- | --- | --- | --- |
| Opening an encrypted archive or encrypted file data | `Password needed` | `{archive} is encrypted. Enter its password to continue.` | `Password`; Unlock, Cancel |
| Opening a 7z archive whose file names are encrypted | `Password needed` | `Enter the password for {archive} to see its file names.` | `Password`; Unlock, Cancel |
| Wrong password at the prompt | `Wrong password` | `That password didn't open {archive}. Check the password and try again, or cancel to leave it as it is.` | `Password` (cleared); Try again, Cancel |
| Wrong password during extraction or testing | `Wrong password` | `The password didn't open {archive}. Try again with another password, or cancel. Entries already extracted are listed in the transfer panel.` | `Password`; Try again, Cancel |
| Encrypted archive opened, then the prompt was canceled | `Encrypted archive` (tab placeholder) | `Enter the password to see the files in {archive}.` | Enter password |

If the archive has encrypted names and the password is canceled, show no entry names and no partial names in the
tab. A wrong password never reveals whether a particular name existed.

### Broken or incomplete archives

| When | Title | Body | Buttons |
| --- | --- | --- | --- |
| The archive can't be opened | `Can't open this archive` | `{archive} is damaged, incomplete or not a supported archive. Copy or download it again, or open it with a newer 7-Zip.` | Retry, Close |
| The file isn't an archive (for example, random bytes named .zip) | `This isn't an archive` | `{name} isn't a ZIP, 7z, tar.gz or other archive Conqueror can open. Check the file type, or open it with another app.` | Close |
| A 7z, ZIP or tar.gz ends too early or is cut short | `This archive is incomplete` | `{archive} ends before all its data. Download or copy it again, then choose Retry.` | Retry, Close |
| A split archive is missing a part | `Part of the archive is missing` | `{archive} needs {missing} in the same folder. Put all the parts back, then choose Retry.` | Retry, Close |
| A missing part is found during extraction | `Extraction stopped` | `{archive} needs {missing}. Entries already extracted are listed in the transfer panel. Put the part back, then retry the remaining entries.` | Retry, View details, Close |
| An entry doesn't match its checksum or data is damaged | `Extraction finished with problems` | `{done} entries extracted, {failed} failed and {skipped} skipped. Review the transfer panel before using the extracted files.` | View details, Dismiss |
| Archive uses a method or format this engine can't open | `Unsupported archive` | `This archive uses a compression method or format that this version of the 7-Zip engine doesn't support. Update Conqueror, or extract it with a newer 7-Zip.` | Close |
| Test integrity finds no errors | `Archive is intact` (toast) | `Tested {count} entries in {archive}. No errors found.` | Dismiss |
| Test integrity finds errors | `This archive has problems` | `{count} entries failed the integrity test. Review the transfer panel before extracting.` | View details, Dismiss |

The transfer panel lists each failed or missing entry by name. Use `Retry` only for the entries that failed, never
for the ones already extracted.

### Entries refused as unsafe

Before writing, check every entry's destination path, name and links. Refused entries are skipped; safe entries
continue to extract. The summary follows the extraction:

| When | Title | Body | Buttons |
| --- | --- | --- | --- |
| One entry was refused | `One entry was skipped` | `One entry in {archive} could write outside {destination} or uses a name Windows doesn't allow. It was skipped. Review the transfer panel.` | View details, Dismiss |
| Several entries were refused | `Some entries were skipped` | `{count} entries in {archive} could write outside {destination} or use names Windows doesn't allow. They were skipped. Other entries were extracted. Review the transfer panel.` | View details, Dismiss |
| A link entry is refused | `Link skipped` | `{entry}: skipped because {reason}. Other entries were extracted.` | View details, Dismiss |

Per-entry lines in the transfer panel:

`{entry}: skipped because {reason}.`

| Cause | `{reason}` |
| --- | --- |
| `..` would leave the destination | `the path goes up out of the folder` |
| Drive letter, UNC path, `\\?\`, `\\.\` or a leading separator | `the path is an absolute path` |
| Reserved device name, invalid character, colon or trailing space or period | `Windows doesn't allow this name` |
| Result longer than the path limit | `the path is too long` |
| No name is left after cleanup | `the name is empty` |
| A symbolic link or hard link target is outside the destination, or its final path leaves the destination | `the link points outside the folder` |
| A link points through an earlier link that leaves the destination | `the link goes through another link outside the folder` |
| A case-only name collision on Windows | Use the extraction conflict question below (`Name already in use`). |

Unsafe entries are never written, and a refused entry never counts as extracted. If an archive contains only
unsafe entries, show `No entries were extracted` with the body `Every entry in {archive} was skipped because it
could write outside {destination} or uses a name Windows doesn't allow.` and buttons `View details`, `Dismiss`.

### Extraction conflicts and outcomes

| Where it appears | Title | Body | Buttons |
| --- | --- | --- | --- |
| Extraction destination already has the entry name | `Name already in use` | `{destination} already contains {name}. Choose what to do with this archive entry.` | Replace, Skip, Keep both, Cancel |
| Apply one choice to the rest | `Apply to remaining conflicts?` | `Use this choice for the remaining name conflicts in this job? Review the affected names first.` | Apply to all, This item only, Cancel |
| Extraction complete, one entry | `Extraction complete` (toast) | `Extracted {name} to {destination}.` | Open destination, Dismiss |
| Extraction complete, many entries | `Extraction complete` (toast) | `Extracted {count} entries to {destination}.` | Open destination, Dismiss |
| Extraction canceled before any entry | `Extraction canceled` (toast) | `No entries were extracted.` | Dismiss |
| Extraction canceled after some entries | `Extraction canceled` (toast) | `{done} entries were extracted before cancellation. Review the transfer panel.` | View details, Dismiss |
| Extraction failed for some entries | `Extraction finished with problems` (toast) | `{done} entries extracted, {failed} failed and {skipped} skipped. Review the transfer panel before using the extracted files.` | View details, Dismiss |

Explain the conflict choices in the sheet, next to the buttons:

| Choice | Help text |
| --- | --- |
| Replace | `Replace puts the archive entry in place of the existing file. If a folder is already here, its contents are merged and files that aren't in the archive stay.` |
| Keep both | `Keep both extracts the entry under a free name such as {name} (2). Nothing already there is replaced.` |
| Skip | `Skip leaves the existing item and doesn't extract this entry.` |

Never replace a folder's unrelated files. If an archive has two entries that map to the same path after path
cleanup or differ only in case on Windows, apply the same `Name already in use` question to the second entry; it
must not silently overwrite the first.

### Changing an archive

These texts are for Add files…, paste, drop, Rename and Delete in an archive tab. Each change makes a new archive
next to the old one, tests it with the same password, and then replaces the old archive.

| When | Title | Body | Field and buttons |
| --- | --- | --- | --- |
| Rename (F2) | `Rename` | `Rename "{entry}" in "{archive}".` | `Name` (the old name, selected); Rename, Cancel |
| The new name is taken | | `An item named "{name}" is already here. Choose another name.` | Under the field |
| Delete one entry (Del) | `Delete "{entry}"?` | `This removes "{entry}" from "{archive}".` (a folder: `This removes the folder "{entry}" and everything in it from "{archive}".`) | Delete, Cancel |
| Delete several entries | `Delete {count} entries?` | `This removes {count} entries from "{archive}". A folder is removed with everything in it.` | Delete, Cancel |
| Under each Delete question | | `Entries deleted from an archive don't go to the Recycle Bin. You can't undo this.` | |
| Added items have names that are taken | `Name already in use` | `"{archive}" already has "{name}" in this folder.` (several: `"{archive}" already has {count} of these names in this folder.`) | Replace, Skip, Cancel |
| Notes under that question | | `Replace puts the new item in place of the entry. A folder is merged: entries that aren't in the new folder stay.` and, when some names are free, `Skip adds only the items whose names are free.` | |

Toasts and transfer panel outcomes:

| When | Title | Text |
| --- | --- | --- |
| The change is done (toast) | | `Archive updated. Updated "{archive}" in {folder}.` |
| The change is canceled | `Update canceled` | `The original archive was not changed.` |
| The archive changed on disk after Conqueror read it | `The archive changed` | `"{archive}" changed after Conqueror read it, so nothing was changed. Conqueror read it again. Try again.` |
| The archive has errors | `Can't change this archive` | `"{archive}" has errors, so it can't be changed safely. Extract the files, then compress them into a new archive.` |
| A new name isn't allowed in the archive | `Name not allowed` | `A name isn't allowed in an archive. The archive was not changed. Choose another name.` |
| A rename goes onto a name that is taken | `Name already in use` | `"{archive}" already has an item with that name in this folder. The archive was not changed. Choose another name.` |
| Any other refusal | `Can't change this archive` | `This action isn't available for this archive. "{archive}" was not changed.` |
| The archive is in the selection to add (toast) | | `Can't add an archive to itself.` |
| Paste with no files on the clipboard (toast) | | `The clipboard has no files to add to the archive.` |
| A drop of virtual files, for example from an email (toast) | | `Save the files to a folder first, then add them to the archive.` |

Tooltips of unavailable change commands, after the format rows in the capability table below:

| When | Explanation |
| --- | --- |
| A split archive (`.001`) | `Can't change a split archive. Extract the files, then compress them into a new archive.` |
| Another change of the same archive runs | `Wait for the archive to finish updating, then try again.` |
| Rename with more than one entry selected | `Select one entry to rename.` |

Cut and paste into an archive copies the files. Conqueror doesn't delete the source files after an add.

### Preview of entries

The preview pane shows a text or picture entry of 16 MB or smaller from a temporary copy. The copy is made when
the entry gets the focus and is deleted when the focus moves. A preview never asks for a password: in an
encrypted archive that is still locked, the pane shows only the icon and the details.

### Capability table and unavailable actions

Use these column headings and values in README and in the archive manager's capability table:

| Format | Open and extract | Create | Add, rename and delete | AES-256 encryption | Hide file names | Split volumes |
| --- | --- | --- | --- | --- | --- | --- |
| ZIP | Yes | Yes | Yes | Yes | No | Yes |
| 7z | Yes | Yes | Yes | Yes | Yes | Yes |
| tar.gz | Yes | Yes | No | No | No | No |
| RAR | Yes | No | No | No | No | No |

Unavailable controls are disabled, with the explanation as their tooltip and accessible description. Use these
strings, choosing the row that matches the format and action:

| Format and action | Explanation |
| --- | --- |
| RAR: create or compress | `Can't create a RAR archive. Conqueror can open and extract RAR files. Choose ZIP or 7z instead.` |
| RAR: add, rename or delete entries | `Can't change a RAR archive. RAR archives are read-only here. Extract the files, then compress them into a new 7z or ZIP archive.` |
| RAR: encryption or file-name encryption | `Can't encrypt a RAR archive here. RAR archives are read-only. Extract the files and make a new 7z or ZIP archive if you need encryption.` |
| tar.gz: add, rename or delete entries | `tar.gz archives are created and extracted, not edited in place. Extract the files, change them, then compress them again.` |
| tar.gz: encryption | `tar.gz doesn't support encryption. Choose 7z or ZIP to add a password.` |
| tar.gz: hide file names | `tar.gz can't hide file names. Choose 7z to encrypt file names.` |
| tar.gz: solid mode | `Solid mode isn't available for tar.gz. Choose 7z to compress files together.` |
| tar.gz: split volumes | `tar.gz doesn't support split volumes. Choose 7z instead.` |
| ZIP: hide file names | `File names in ZIP archives stay visible. Choose 7z to encrypt file names.` |
| Any format: encryption | `{format} doesn't support encryption. Choose 7z or ZIP to add a password.` |
| Any format: option not supported | `{option} isn't available for {format}. Choose another option or format.` |
| Any unavailable action | `This action isn't available for {format} archives.` |

### Archive jobs in the transfer panel

Archive jobs use the same transfer panel as file operations. The panel shows each job's name, stage, sizes,
ratio, elapsed time and Cancel button.

| Where it appears | Label | Details |
| --- | --- | --- |
| Job while compressing new items | `Compressing {output}` | Reads source files and writes the sibling temporary archive. |
| Job while updating an archive | `Updating {archive}` | Copies unchanged entries and writes the sibling temporary archive. |
| Job while verifying | `Verifying {output}` | Checks the temporary archive before it is kept. |
| Job during final commit | `Saving {output}` | Moves the verified archive into place; if replacing an archive, replaces the old one only now. |
| Job while extracting | `Extracting {archive}` | Writes entries to `{destination}`. |
| Job while testing | `Testing {archive}` | Reads and checks entries without writing files. |
| Metrics: compression or update | `Input {size}`, `Output {size}`, `Ratio {percent}%`, `Elapsed {duration}` | Input and output sizes are formatted with units; ratio is one decimal place, for example `42.3%`. |
| Metrics: extraction | `Extracted {size}`, `Elapsed {duration}` | Shows bytes written so far. |
| Cancel button | `Cancel` | Accessible description: `Cancel {verb} {archive}.` |
| Done state | `Done` | Show Open destination and Copy archive. |
| Completion actions | `Open destination`, `Copy archive` | `Open destination` opens the folder holding the completed archive. `Copy archive` puts the completed archive on the clipboard so it can be pasted elsewhere. |
| Full archive output path action | `Copy archive path` | Copies the completed archive's full path as text. |

Stage names in the job panel use the progressive forms above. When the job finishes:

| Outcome | Title or toast | Body | Buttons |
| --- | --- | --- | --- |
| New archive created | `Archive created` | `Created {output} in {destination}.` | Open destination, Copy archive, Dismiss |
| Existing archive updated | `Archive updated` | `Updated {archive} in {destination}.` | Open destination, Copy archive, Dismiss |
| Canceled before changing the original | `Compression canceled` | `The original archive was not changed.` | Dismiss |
| Canceled while creating a new archive | `Compression canceled` | `The incomplete archive was removed.` | Dismiss |
| Update or creation failed | `Couldn't save the archive` | `The original archive was kept and the temporary file was removed. Check free space and permissions in {destination}, then try again.` | Try again, Dismiss |
| Not enough free space | `Not enough space` | `There isn't enough free space in {destination}. Free some space, then try again. The original archive was not changed.` | Retry, Open destination, Dismiss |
| Verification failed | `Couldn't verify the archive` | `The new archive didn't pass verification, so the original was kept. Try again, and check that the drive isn't full or failing.` | Retry, Dismiss |
| 7-Zip worker stopped unexpectedly | `Compression stopped unexpectedly` | `7-Zip stopped while {verb} {archive}. The original archive was kept and incomplete files were removed. Try again.` | Retry, Dismiss |
| Password wrong during extraction | `Wrong password` | The same prompt as "Wrong password during extraction or testing" above. | Try again, Cancel |
| Extraction canceled with partial results | `Extraction canceled` | `{done} entries were extracted before cancellation. Review the transfer panel.` | View details, Dismiss |

If the user cancels during verification or saving, preserve the original archive and say `The original archive was
not changed.` If publication is interrupted, keep the sibling temporary file long enough to offer `Try again` or
`Dismiss`; never leave a half-written file under the archive's final name.

## Motion and glass settings

Settings > Appearance:

| Control | Choices | Help text |
| --- | --- | --- |
| `Motion` | `Follow Windows`, `Full`, `Reduced` | Follow Windows: `Follow Windows uses Animation effects in Windows Settings > Accessibility > Visual effects.` Full: `Full: panels, menus and indicators move, whatever Windows' setting is.` Reduced: `Reduced: panels, menus and indicators change at once, without movement.` |
| `Glass` (Liquid glass group) | `Frosted`, `Clear`, `Opaque` | Opaque: `Opaque: solid surfaces. The desktop doesn't show through, and Conqueror doesn't read it.` In Normal: `Only used by the Liquid style.` |

The saved values are `motion` = `system`, `full` or `reduced`, and `glass` = `frosted`, `clear` or `opaque`.

## Folder sizes at a glance

### Size column and tile states

Folder sizes use exactly the format of the file sizes in the same column (`fmt_size`: `860 MB`, `12.4 GB`, and
`1 KB` for anything under a kilobyte, rounded up), so a folder and a file of the same size read the same. Sizes are
decimal by default (1 KB = 1,000 bytes, so a 2 TB drive reads `2 TB`); View > Sizes switches files, folders and
drives together to 1,024 bytes, as Explorer. A fixed-GB preference isn't built. Put the folder size in the Size column in Details, beside or below the folder name in List and Thumbnails.

| State | Display in the Size column or on the tile | Accessible name | Meaning |
| --- | --- | --- | --- |
| Calculating, no cached total | `Calculating…` | `{folder}, calculating size` | A calculation is queued or running and no complete or partial total is available yet. |
| Cached complete, non-empty | `{size}` (for example `12.4 GB`) | `{folder}, size {size}` | A cached or fresh complete total is shown immediately. The tooltip says whether it came from cache. |
| Cached, being recalculated | `{size}` while the new calculation runs | `{folder}, size {size}, recalculating` | The previous total stays visible until the new one replaces it. |
| Complete, empty folder | `0 KB` | `{folder}, size 0 KB` | Only a completely counted empty folder shows zero. A folder with unreadable children never shows zero. |
| Not calculated (on demand: automatic calculation off, or a network, removable or cloud location) | nothing: the cell is empty | `{folder}, size not calculated` | Nothing has been measured. The tooltip says how to measure it. An empty cell keeps a whole network folder from reading `Unavailable` on every row. |
| Partial (some folders skipped) | `At least {size} ({count} folder skipped)` for one; `At least {size} ({count} folders skipped)` for several | `{folder}, at least {size}, {count} folders skipped` | Access was denied or some contents couldn't be read. The total is the least it can contain. Example: `At least 4.2 GB (1 folder skipped)`. |
| Unavailable | `Unavailable` | `{folder}, size unavailable` | A calculation was tried and failed: access denied to the folder itself, offline, gone. The tooltip gives the reason and what to do next. |

A file row keeps its own file size. A selected folder's size is not changed by whether it is selected. Sort by the
underlying byte count, not by the displayed text; folders not calculated sort after every calculated one. Only the
complete empty-folder state shows zero (`0 KB`); an incomplete folder with nothing readable shows
`At least 0 KB (1 folder skipped)`.

The accessible name column is what a screen reader says for the size: Conqueror reads it as part of the row's
details after the type ("Folder, 12.4 GB, modified ..."), so the folder's name isn't repeated there.

For a selection of folders, show the total below or beside the file list:

| State | Text |
| --- | --- |
| Complete selection total | `{count} folders selected: {size}` or `Selected: {size}` |
| Partial selection total | `Selected: at least {size} ({count} folders skipped)` |
| Calculating selection total | `Calculating selected size…` |
| Unavailable selection total | `Selected: size unavailable` |

Overlapping selected folders count once; don't add a parent folder and its selected subfolder twice.

### Tooltip and accessible description

Show the same text as a hover tooltip, a focus tooltip and the accessible description for the size value.

Complete folder (fresh calculation):

```
{folder}
{size}
Exact size: {bytes} bytes
{files} files, {folders} folders
Calculation time: {duration}
Calculated just now.
Counts every listed file inside; a file with several hard links counts once for each name. Junction and symlink folders aren't followed or counted.
```

Complete folder (cached result):

```
{folder}
{size}
Exact size: {bytes} bytes
{files} files, {folders} folders
Calculation time: {duration}
Cached result. Choose Recalculate to update it.
Counts every listed file inside; a file with several hard links counts once for each name. Junction and symlink folders aren't followed or counted.
```

While recalculating a cached result, replace the state line with `Recalculating…` and keep the previous exact
values visible until the new result arrives.

Partial folder (some subfolders skipped):

```
{folder}
At least {size}
Exact bytes counted: {bytes} bytes
{files} files, {folders} folders
{count} folder skipped
Calculation time: {duration}
{Calculated just now. | Cached result. Choose Recalculate to update it.}
Includes every folder that could be read. Skipped folders and junction or symlink folders aren't included.
```

Use `{count} folders skipped` when `{count}` isn't 1. The exact bytes counted is the known total for the folders
that were read, so the displayed size says `At least` and includes the skipped count.

Unavailable or not calculated folder:

```
{folder}
{Size unavailable | Size not calculated}
{reason}
```

The first three reasons below are "not calculated"; the rest are "unavailable".

| Cause | `{reason}` |
| --- | --- |
| Automatic calculation is off and there is no cached total | `Automatic size calculation is off. Choose Calculate now to measure this folder.` |
| Network, removable drive or cloud location that hasn't been calculated | `This location is calculated only when you ask. Choose Calculate now to measure this folder.` |
| The folder changed since it was cached and automatic calculation is off | `This folder changed since its size was calculated. Choose Calculate now or Recalculate.` |
| Access denied | `You don't have permission to read this folder. Ask for access, then choose Calculate now.` |
| Offline or disconnected location | `This location is offline or disconnected. Reconnect it, then choose Calculate now.` |
| Folder no longer exists | `This folder is no longer available. Refresh the folder to see what is there now.` |

For an empty complete folder, the tooltip uses the complete template with `0 KB`, `Exact size: 0 bytes` and
`0 files, 0 folders`. Use `1 file` and `1 folder` for singular counts. `{duration}` is the measured calculation
time, for example `0.8 s` or `1.2 s`.

### Actions

| Where it appears | Text | Description and expected result |
| --- | --- | --- |
| Command bar, context menu, palette, tooltip for an unavailable folder | `Calculate now` | `Measure the selected folder's size now. Use this for network, removable and cloud folders, or when automatic calculation is off.` The folder shows `Calculating…`, then the size, `At least …` or `Unavailable`. |
| Context menu, palette, tooltip for a cached folder | `Recalculate` | `Measure the selected folder again and replace the cached size.` Keep showing the old size with `Recalculating…` until the new result arrives. |
| Invoked with no folder selected | Toast: `Select a folder to calculate its size.` | Dismiss. |
| Calculate now or Recalculate on a folder that is gone | Toast: `{folder} is no longer available. Refresh the folder, then try again.` | Dismiss. |
| Calculate now on a folder without permission | Toast: `You don't have permission to read {folder}. Ask for access, then try again.` | Dismiss. |
| Calculate now on an offline or disconnected location | Toast: `{folder} is offline or disconnected. Reconnect it, then try again.` | Dismiss. |

The Size cell, tile line and their accessible name update in place when a result arrives. Keep the selected row
anchored and the keyboard focus where it was.

### Setting

| Where it appears | Label | Help text | Choices |
| --- | --- | --- | --- |
| More menu, Settings, command palette | `Calculate folder sizes automatically` | `Measure folders in the background while you browse so their sizes appear in the Size column and on tiles. Turn this off to calculate only when you choose Calculate now. Network, removable and cloud folders are never scanned automatically.` | On, Off (default On) |

When this setting is Off:

| Folder state | Display and tooltip |
| --- | --- |
| Cached total still valid | Show the cached `{size}`; tooltip says `Cached result. Choose Recalculate to update it.` and `Automatic size calculation is off.` |
| No cached total | Leave the cell empty; tooltip says `Automatic size calculation is off. Choose Calculate now to measure this folder.` |
| Folder changed since it was cached | Leave the cell empty; tooltip says `This folder changed since its size was calculated. Choose Calculate now or Recalculate.` |

`Calculate now` works with the setting Off and calculates the selected folder once. Network, removable and cloud
locations still leave the cell empty, with the tooltip `This location is calculated only when you ask. Choose Calculate now to
measure this folder.` until Calculate now is chosen, even when automatic calculation is On. Cached totals remain
visible when the setting is turned Off, and turning it On starts calculating visible folders that have no cached
total.
