# Code editor wording (milestone 10)

Use these strings in Normal and Liquid. Replace `{name}`, `{size}`, `{count}`, `{files}`, `{matches}` and
`{reason}` with the value shown in the interface. Quote file names. Sentence case, plain words, no exclamation
marks. The table of section 2.9 of `docs/plans/m10-code-editor.md` is the source of the first table. Use each
string exactly as it is written here.

## Plan strings

| Where | Text |
| --- | --- |
| Tab strip | `Editor` |
| Pane and context menu | `Open in editor` |
| Empty workspace | `Select a text file and choose "Open in editor", or type :coder and a file name.` |
| Read-only, encoding | `Read-only: this file is not UTF-8.` |
| Read-only, line endings | `Read-only: this file has mixed line endings.` |
| Read-only, attribute | `Read-only: the file has the read-only attribute.` |
| Read-only, hard links | `Read-only: the file has more than one hard link.` |
| Read-only, archive | `Read-only: this is a copy from the archive.` |
| Binary notice | `"{name}" is not a text file.` with the button `Show in hex view` |
| Too large | `"{name}" is {size}. The editor opens files up to 16 MB.` with `Show in hex view` |
| Online-only | `"{name}" is online-only. Download it to open it here.` |
| Long line | `"{name}" has a very long line. It opens in the hex view.` |
| Kept changes (toast) | `"{name}" has changes that are not saved. It stays open in the editor.` |
| Close document sheet | `Save the changes to "{name}"?` with `Save`, `Don't save`, `Cancel` |
| Close window sheet | `{count} documents have changes that are not saved.` with `Save all`, `Don't save`, `Cancel` |
| Changed on disk sheet | `"{name}" changed on disk after you opened it.` with `Overwrite`, `Cancel` |
| Save failed (toast) | `"{name}" was not saved: {reason}. The file on disk did not change.` |
| Saved (announce only) | `Saved "{name}".` |
| Not valid pattern | `The pattern is not valid: {reason}` |
| Slow pattern | `The pattern is too slow. The search stopped.` |
| Folder search progress | `{files} files searched, {matches} matches` |
| Folder search skipped | `{count} files were skipped (binary, large, not UTF-8 or online-only).` |
| Folder search limit | `Only the first 50,000 matches are shown.` |
| Review sheet title | `Replace {matches} matches in {files} files?` |
| Review sheet note | `This changes the files on disk. You cannot undo it here.` |
| Review sheet buttons | `Run`, `Cancel` |
| Result rows | `Replaced {count}`, `Skipped: changed after the search`, `Skipped: open with changes`, `Failed: {reason}` |
| No document | `Open a file in the editor first.` |
| No symbols | `This document has no symbols.` |

## Strings that step 4 adds

The plan does not name these strings. They follow the same rules.

| Where | Text |
| --- | --- |
| Close window sheet, one document | `1 document has changes that are not saved.` |
| `:coder` with a folder | `Name a file to open it in the editor.` |
| `:coder` with a file that is not there | `"{name}" is not there.` |
| Too many documents (toast) | `Close a document first. The editor opens 32 documents at most.` |
| Read error notice | `"{name}" could not be read: {reason}.` |
| Loading notice | `Opening "{name}"` |
| Changes dot, for screen readers | `{name}, has changes` |
| A part of step 5 (toast) | `This part of the editor is not ready yet.` |
| Document tabs, list name | `Documents` |
| Document tab close button | `Close document` |
| Tool row, list name | `Editor tools` |
| Tool row buttons | `Save`, `Find`, `Find in folder`, `Go to symbol`, `Word wrap`, `Minimap`, `Hex view` |
| Text area name | `Text of "{name}"` |
| Status line, position | `Line {line}, column {column}` |
| Status line, encoding | `UTF-8`, `UTF-8 with BOM`, `UTF-16 LE`, `UTF-16 BE`, `Not UTF-8` |
| Status line, line endings | `LF`, `CRLF`, `CR`, `Mixed`, `No line ending` |
| Status line, indentation | `Tabs: {count}`, `Spaces: {count}` |
| Status line, plain text | `Plain text` |
| Status line, name for screen readers | `Editor status` |
| Workspace, name for screen readers | `Editor` |

Save failed reasons (the `{reason}` of "Save failed"):

| Cause | Text |
| --- | --- |
| Not UTF-8 | `the file is not UTF-8` |
| Mixed line endings | `the file has mixed line endings` |
| Read-only attribute or hard links | `the file is read-only` |
| Copy from an archive | `it is a copy from the archive` |
| Larger than 16 MB | `the text is larger than 16 MB` |
| Sharing or lock violation | `another app has the file open` |
| Access denied | `you do not have permission` |
| File or path not found | `the file was moved or deleted` |
| Write protect | `the drive is read-only` |
| Disk full | `the disk is full` |
| All other errors | `Windows refused the write` (a read: `Windows refused the read`) |

## Commands

| Command | Title | Help |
| --- | --- | --- |
| `:coder [file]` | `Open the editor` | `Opens the editor, or opens the file that you name in it.` |
| `:coder save` | `Save` | `Saves the document.` |
| `:coder close` | `Close document` | `Closes the document. It asks first when the document has changes.` |
| `:coder next` | `Next document` | `Shows the next document.` |
| `:coder previous` | `Previous document` | `Shows the previous document.` |
| `:coder find` | `Find in document` | `Opens the find bar of the document.` |
| `:coder replace` | `Replace in document` | `Opens the replace bar of the document.` |
| `:coder goto [line]` | `Go to line` | `Moves to the line that you name, or opens the bar for a line number.` |
| `:coder symbol` | `Go to symbol` | `Shows the symbols of the document.` |
| `:coder folder [folder]` | `Find in folder` | `Searches the text of the files in a folder.` |
| `:coder wrap` | `Word wrap` | `Turns word wrap on or off.` |
| `:coder minimap` | `Minimap` | `Shows or hides the minimap.` |
| `:coder hex` | `Hex view` | `Shows the bytes of the file.` |
