# Code editor wording (milestone 10)

Use these strings in Normal and Liquid. Replace `{name}`, `{size}`, `{count}`, `{files}`, `{matches}` and
`{reason}` with the value shown in the interface. Quote file names. Sentence case, plain words, no exclamation
marks. The table of section 2.9 of `docs/plans/m10-code-editor.md` is the source of the first table. Use each
string exactly as it is written here.

The rules for all areas are in `docs/notes/product-voice.md`.

## Plan strings

| Where | Text |
| --- | --- |
| Tab strip | `Editor` |
| Pane and context menu | `Open in editor` |
| Empty workspace | `Select a text file and choose "Open in editor", or enter :coder and a file name.` |
| Read-only, encoding | `Read-only: this file is not UTF-8.` |
| Read-only, line endings | `Read-only: this file has mixed line endings.` |
| Read-only, attribute | `Read-only: the file has the read-only attribute.` |
| Read-only, hard links | `Read-only: the file has more than one hard link.` |
| Read-only, archive | `Read-only: this is a copy from the archive.` |
| Binary notice | `"{name}" isn't a text file.` with the button `Show in hex view` |
| Too large | `"{name}" is {size}. The editor opens files up to 16 MB.` with `Show in hex view` |
| Online-only | `"{name}" is online-only. Download it to open it here.` |
| Long line | `"{name}" has a very long line. It opens in the hex view.` |
| Kept changes (toast) | `"{name}" has unsaved changes. It stays open in the editor.` |
| Close document sheet | `Save the changes to "{name}"?` with `Save`, `Don't save`, `Cancel` |
| Close window sheet | `{count} documents have unsaved changes.` with `Save all`, `Don't save`, `Cancel` |
| Changed on disk sheet | `"{name}" changed on disk after you opened it.` with `Overwrite`, `Cancel` |
| Save failed (toast) | `"{name}" wasn't saved because {reason}. The file on disk didn't change.` |
| Saved (announce only) | `Saved "{name}".` |
| Not valid pattern | `The pattern isn't valid: {reason}` |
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
| Close window sheet, one document | `1 document has unsaved changes.` |
| `:coder` with a folder | `Name a file to open it in the editor.` |
| `:coder` with a file that is not there | `Can't find "{name}".` |
| Too many documents (toast) | `Close a document first. The editor opens 32 documents at most.` |
| Read error notice | `Couldn't read "{name}" because {reason}.` |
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
| Access denied | `you don't have permission` |
| File or path not found | `the file was moved or deleted` |
| Write protect | `the drive is read-only` |
| Disk full | `the disk is full` |
| All other errors | `Windows refused the write` (a read: `Windows refused the read`) |

## Commands

| Command | Title | Help |
| --- | --- | --- |
| `:coder [file]` | `Open the editor` | `Opens the editor, or opens the file that you name in it.` |
| `:coder save` | `Save` | `Saves the document.` |
| `:coder close` | `Close document` | `Closes the document. Asks first if the document has changes.` |
| `:coder next` | `Next document` | `Shows the next document.` |
| `:coder previous` | `Previous document` | `Shows the previous document.` |
| `:coder find` | `Find in document` | `Opens the find bar of the document.` |
| `:coder replace` | `Replace in document` | `Opens the replace bar of the document.` |
| `:coder goto [line]` | `Go to line` | `Moves to the line that you name, or opens the bar for a line number.` |
| `:coder symbol` | `Go to symbol` | `Shows the symbols of the document.` |
| `:coder folder [folder]` | `Find in folder` | `Searches the text of the files in a folder.` |
| `:coder wrap` | `Word wrap` | `Turns word wrap on or off.` |
| `:coder minimap` | `Minimap` | `Shows or hides the minimap.` |
| `:coder changes` | `Changed lines` | `Shows or hides the marks on added and changed lines.` |
| `:coder next-change` | `Next change` | `Goes to the next added or changed line.` |
| `:coder previous-change` | `Previous change` | `Goes to the added or changed line before this one.` |
| `:coder hex` | `Hex view` | `Shows the bytes of the file.` |
| `:coder encoding [encoding]` | `Save with encoding` | `Sets the encoding that the next save uses.` |
| `:coder reopen [encoding]` | `Reopen with encoding` | `Reads the file again with the encoding that you name.` |
| `:coder eol [eol]` | `Line endings` | `Sets the line endings that the next save uses.` |

## Safe saving

Section 2.10 of `docs/plans/m10-safe-saving.md` is the source. Steps 3 and 4 use the strings for the change bar,
the compare tab and the large file mode. Step 2 uses the strings for the encoding and the line endings.

| Where | Text |
| --- | --- |
| Read-only, encoding (replaces the old string) | `Read-only: the editor can't keep the bytes of this file unchanged.` |
| Save failed reason, encoding | `the editor can't keep the bytes of this file unchanged` |
| Gone sheet (save) | `"{name}" is no longer on the disk.` with `Save again`, `Cancel` |
| Encoding sheet | `"{name}" has characters that {encoding} can't store. The first one is on line {line}.` with `Save as UTF-8`, `Cancel` |
| Reopen refused (toast) | `Save or close the changes first.` |
| ANSI refused (toast) | `ANSI isn't available because the system code page is UTF-8.` |
| Change bar | `"{name}" changed on disk. Your changes aren't saved.` with `Compare`, `Reload`, `Keep my changes` |
| Reloaded (announce only) | `"{name}" changed on disk. The editor shows the new text.` |
| Reload refused, read-only on disk (toast) | `"{name}" now opens read-only, so reloading would lose your changes. Your changes stay.` |
| Deleted bar | `"{name}" is no longer on the disk.` with `Save again`, `Close` |
| Moved bar | `"{name}" was renamed or moved to "{path}".` with `Use the new path`, `Keep the old path` |
| Compare tab | `Compare: {name}` |
| Compare, no difference | `The file on disk and the editor have the same text.` |
| Compare, too different | `The texts are too different to compare here.` |
| Large file notice (pane) | `"{name}" is {size}. It opens read-only in the editor.` with `Open in editor`. The pane shows it only when the large-file view cannot start. |
| Large file line (pane) | `Large file: read-only.` under the size and the time. The pane shows the lines of the large-file view under it. |
| Large, size | `Read-only: the file is larger than 16 MB.` |
| Large, long line | `Read-only: the file has a line longer than 32 KB.` |
| Large, scan | `Reading lines: {percent} %` |
| Large, find | `Not found after line {line}.` |
| Large, find from the first line | `Not found.` |
| Large, find progress | `Search: {percent} %` |
| Large, tools | `Go to line`, `Go`, `Find`, `Match case`, `Next`, `Stop`, `Show in hex view` |
| Large, line not read yet | `Line {line} shows when the editor has read it.` |
| Large, go to line not valid | `Enter a line number, for example 5000000.` |
| Large, find text not valid | `Enter one line of text to find.` |
| Large, read error | `Couldn't read the file.` (the view or the find), `Couldn't read the line.` (a row) |
| Large, copy (toast) | `Copied line {line}.`, `Copied the first 1 MB of line {line}.`, `Couldn't read line {line}.` |
| Large, status line | `{count} lines` or `1 line`, then the encoding, the line endings and the read-only reason |
| Large, not text | `"{name}" isn't a text file.` (the first 64 KB are binary; the hex view opens) |
| Large, change bar | `"{name}" changed on disk.` with `Reload` |
| Compare, read-only reason | `Read-only: this is a comparison, not a file.` and `it is a comparison, not a file` |
| Compare, headers | `--- {name} (the file on disk)` and `+++ {name} (the editor)` |
| Change bar, not text | `"{name}" changed on disk, and the editor can't show it as text. Your changes stay.` |
| Replace, no memory | `The replace stopped because there isn't enough memory.` |
| Picker wait | `Reading the symbols…` |
| Picker timeout (toast) | `The symbols aren't ready. Try again.` |
| Replace, not valid | `The replacement isn't valid: {reason}. Nothing was replaced.` |
| Replace, slow | `The pattern is too slow. Nothing was replaced.` |
| Replace, too many | `There are more than 100,000 matches. Nothing was replaced.` |
| Folder result rows | `Failed: the replacement isn't valid`, `Failed: the pattern is too slow` |
| Review sheet error | `The replacement isn't valid: {reason}` |

Status line (step 2): the encoding is `UTF-8`, `UTF-8 with BOM`, `UTF-16 LE`, `UTF-16 BE`, `UTF-16 LE without BOM`,
`UTF-16 BE without BOM` or `ANSI ({code page name})`. The line endings are `CRLF`, `LF`, `CR` or `Mixed ({new_eol})`.
The status menus use the titles `Save with encoding` and `Reopen with encoding` for the encoding and `Line endings`
for the line endings.

Replaced strings. Do not use them. Each one has a new string in the table above:

| Replaced string | Status |
| --- | --- |
| `Read-only: this file is not UTF-8.` | Replaced in step 2 by the read-only string for the encoding. |
| `Read-only: this file has mixed line endings.` | Replaced in step 2. The editor saves all line endings, so no string is needed. |
| `"{name}" has a very long line. It opens in the hex view.` | Replaced by the large file strings. Step 4 removed it from the code. |
| `"{name}" is {size}. The editor opens files up to 16 MB.` | Replaced by the large file notice. Step 4 removed it from the code. |
