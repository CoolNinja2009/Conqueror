# Code editor (milestone 10)

This note tells how the code editor works and what its limits are. The plan is
`docs/plans/m10-code-editor.md`. The strings of the interface are in `docs/notes/m10-wording.md` and, for the
parts of step 5, in the last section of this note.

## Parts

| Layer | Files | Contents |
| --- | --- | --- |
| Bare editor | `..\Bare\src\core\doc*.c` | The text view, the gutter, styled runs, the find bar, the minimap. |
| Editor core | `src/ed/` (library `conq_editor`) | The loader, the save, regular expressions (PCRE2), the folder search and replace, syntax (tree-sitter), the hex reader. It has no Bare, so the headless tests link it. |
| Editor UI | `src/ui_coder.c` | The documents, the preview pane, the Editor tab (the workspace), the save sheets, the symbol picker. |
| | `src/ui_coder_find.c` | The folder search panel, the review sheet and the result sheet. |
| | `src/ui_hex.c` | The hex view. |

All tree-sitter work and all `BareDoc` work is on the UI thread. The loader, the folder search and the folder
replace each have one worker thread. They share data with the UI only through a `PlatLock` and atomic flags.
The app joins each worker before it ends.

## Limits

| Limit | Value | Where |
| --- | --- | --- |
| Largest file that opens as text | 16 MB (`ED_TEXT_MAX`) | `src/ed/edfile.h` |
| Longest line; a longer line gives the hex view | 32,768 bytes (`ED_LINE_MAX`) | `src/ed/edfile.h` |
| Largest document with syntax colours | 2 MB (`ED_SYNTAX_MAX`) | `src/ed/edfile.h` |
| Open documents | 32 (`ED_DOCS_MAX`) | `src/ed/edfile.h` |
| Folder search: matches in total | 50,000 | `src/ed/edsearch.h` |
| Folder search: matches in one file | 5,000 | `src/ed/edsearch.h` |
| Folder search: depth of subfolders | 64 | `src/ed/edsearch.h` |
| Folder search: bytes of the line that a match keeps | 200 | `src/ed/edsearch.h` |
| Folder search: a NUL in these first bytes gives a binary file | 8,192 | `src/ed/edsearch.h` |
| Hex view: the window | 4 MB (262,144 rows of 16 bytes) | `src/ui_hex.c` |
| Hex reader: block size and blocks kept | 64 KB, 8 blocks | `src/ed/edhex.h` |
| Symbols in the picker | 4,096 | `src/ui_coder.c` |
| Parse time in one frame | 4 ms | `src/ui_coder.c` |

## Read-only rules

The loader classifies each file (`edfile_classify`). A document can be saved only when it is valid UTF-8 with
one line-ending style. For such a document, "load, then save without a change" gives the same bytes.

| Cause | Result |
| --- | --- |
| The attribute `RECALL_ON_DATA_ACCESS`, `RECALL_ON_OPEN` or `OFFLINE` | Online-only. The editor does not read the file, because a read downloads it. The hex view does not open it. |
| Larger than 16 MB | Too large. The pane offers the hex view. |
| A NUL byte, or a line longer than 32,768 bytes | The hex view. |
| UTF-16 with a BOM | Text, converted to UTF-8 for the screen, and read-only. |
| Bytes that are not valid UTF-8 | Read-only. Bare shows U+FFFD. |
| Mixed line endings, or a CR without an LF | Read-only. Bare cannot keep them. |
| The read-only attribute | Read-only. |
| More than one hard link | Read-only. A save would break the link. |
| A copy from an archive | Read-only. |

The follow-up task "Safe saving" removes the encoding and line-ending reasons when it can write those forms.

## The save sequence

All writes go through `edfile_save_lines` (a document) or `edfile_save_bytes` (a folder replace).

1. Open the target and get its final path. Save to the final path, so a symbolic link stays a link.
2. Stop if the target now has the read-only attribute or more than one hard link.
3. Stop with "changed on disk" if the size or the written time is different from the values of the last read.
   The UI asks: Overwrite or Cancel.
4. Make a temporary file in the same folder with `PLAT_CREATE_NEW`: `<name>.~conq-<pid>-<n>.tmp`.
5. Write the BOM (when the document has one), then the lines and their line endings, through a 64 KB buffer.
   Flush the file, close it and check its size.
6. Replace the target with `plat_replace_file` (`ReplaceFileW` without a backup). The target keeps its ACL,
   attributes, creation time and alternate data streams (the mark of the web). A new file gets `plat_move`.
7. If a step fails, delete the temporary file and keep the original. The document stays "modified", and a
   toast gives the reason. The save never writes into the original file directly.
8. After success, read the new file data and mark the document as saved.

## Folder search and replace

The panel (`Ctrl+Shift+F` or `:coder folder [folder]`) searches the folder and its subfolders on a worker thread.

- The search does not follow junctions or symbolic links (name-surrogate reparse points). It does not leave the
  folder.
- It does not read: online-only files, files larger than 16 MB, files with a NUL byte in the first 8 KB, files
  that are not valid UTF-8, and hidden or system items when "show hidden" is off. It counts them as skipped. Thus
  it does not read UTF-16 or ANSI files. ripgrep reads them, so the counts of the two tools are the same only
  for the files that both read.
- It matches line by line on the raw bytes. A line ends at LF. A CR without an LF does not end a line, so a file
  with CR line endings is one line for the search, as it is for ripgrep.
- The results are a list grouped by file. Enter or a click opens the file in the workspace and selects the match.

"Replace all" opens the review sheet. Only its Run button starts the replace job.

- The sheet shows the counts, a check box for each file, and the text before and after for the first two
  matches of each file. The text after is made from the 200 bytes that the search kept, so a pattern that looks
  at the rest of the line can show a different text there than the job writes.
- The job uses the pattern and the flags of the search, not the text that is in the fields now.
- For each selected file, the job reads the file again and compares the size, the written time and the hash
  with the search. If one is different, it skips the file ("Skipped: changed after the search").
- The job skips each file that is open in the editor with changes that are not saved ("Skipped: open with
  changes"). It compares the paths without case. A document that has the same file through another path
  (a short name, a link) is not found, but its next save then stops with "changed on disk".
- The job replaces all matches of the pattern in the file, also matches after the limit of 5,000 matches of the
  search. The result row gives the true count.
- The job replaces inside the lines on the raw bytes. All other bytes stay as they are, so the BOM, CR, CRLF
  and mixed line endings survive. It writes each file with the save sequence above.
- After the job, each open document without changes that the job replaced loads again. When you close the
  result sheet, the search runs again.
- There is no undo for a folder replace.
- Stop (or Escape) in the result sheet stops the job before the next file. A file in work is written
  completely or not at all.

## Regular expressions

The find bar and the folder search use PCRE2 10.50 (8-bit, Unicode, no JIT).

- Without "Regular expression", the query is literal text (`\Q...\E`).
- "Whole word" puts `\b(?:` and `)\b` around the pattern. `\b`, `\w` and `\d` know letters and digits that are
  not ASCII (`PCRE2_UCP`).
- Without "Match case", the search ignores case.
- A replacement can use `$1`, `${name}` and `$$`.
- A match is in one line. A pattern cannot match a line break.
- An empty match is not a match.
- Limits of each pattern: match limit 2,000,000, depth limit 2,000, heap limit 16 MB, pattern length 255 bytes,
  parentheses nested 250 deep. A match that gets to a limit is "no match". The folder search counts these lines
  and the panel tells how many there are.
- The find bar stops a pass through the document after 250 ms and shows "The pattern is too slow. The search
  stopped."

## Hex view

The hex view is read-only. It shows the bytes of the file on disk, not the text of the document.

- A row shows the offset, 16 bytes and their ASCII text.
- The view shows a window of 4 MB. Previous and Next move the window. The offset field takes a hexadecimal
  offset (for example `1f400` or `0x1F400`), moves the window and marks the row.
- The reader opens the file for each 64 KB block and closes it again, so the view keeps no handle open.
- A file with a very long line opens in the hex view by itself. A binary file and a file that is too large show
  the button "Show in hex view". `:coder hex` and the Hex view button turn the view on and off.

## Keys

The keys of the editor act only while the workspace is shown or an editor has the focus.

| Keys | Action |
| --- | --- |
| Ctrl+S | Save |
| Ctrl+W | Close the document |
| Ctrl+PgDn, Ctrl+PgUp | The next and the previous document |
| Ctrl+F, Ctrl+H, Ctrl+G | The find bar, the replace bar, go to line |
| Ctrl+Shift+O | Go to symbol |
| Ctrl+Shift+F | Find in folder |
| Alt+Z | Word wrap |
| Escape | Closes the panel, a sheet, the picker or the hex view that has the focus |

In the result list of the panel: Up, Down, Page Up, Page Down, Home and End move the selection, and Enter opens
the file. In the hex view: Up, Down, Page Up and Page Down scroll, and Home and End go to the first and the last
byte. In the review sheet: Space or Enter on a file turns its check box on or off.

## Strings of step 5

These strings follow the rules of `docs/notes/m10-wording.md`.

| Where | Text |
| --- | --- |
| Panel title | `Find in folder` |
| Panel close button | `Close the panel` |
| Panel fields | `Find`, `Replace with`, `Folder` |
| Panel toggles | `Match case`, `Whole word`, `Regular expression` |
| Panel buttons | `Search`, `Stop`, `Replace all…` |
| Panel, results list | `Results` |
| Panel, one file | `1 file searched, {matches} matches` (and `1 match`) |
| Panel, one skipped file | `1 file was skipped (binary, large, not UTF-8 or online-only).` |
| Panel, slow lines | `The pattern was too slow in {count} lines. These lines have no results.` |
| Panel, stopped | `The search stopped.` |
| Panel, folder not found | `"{folder}" is not a folder.` |
| Panel, no folder | `Type the folder to search.` |
| `:coder folder` with a word that is not a folder | `Name a folder to search.` |
| Review sheet | `Find: {query}`, `Replace with: {text}`, the list `Files`, the rows `Before` and `After` |
| Result sheet, while it runs | `Replacing in {files} files`, `{done} of {files} files are done.`, `Stop` |
| Result sheet, at the end | `Replaced {matches} matches in {files} files.`, `{count} files were skipped.`, `{count} files failed.`, `The replace stopped before the end.`, `Close` |
| Result rows (more) | `Waiting`, `Not changed: the replace stopped`, `Failed: there is not enough memory` |
| Replace did not start (toast) | `The replace did not start: {reason}.` |
| Picker field | `Type a part of the name` |
| Picker, nothing found | `Nothing matches` |
| Picker, names for screen readers | `Go to symbol`, `Symbols of "{name}"`, `Symbols` |
| Hex view buttons | `Previous`, `Next`, `Go` |
| Hex view field | `Offset (hexadecimal)` |
| Hex view range | `Bytes {from} to {to} of {size}` (hexadecimal offsets) |
| Hex view, empty file | `The file is empty.` |
| Hex view, bad offset | `Type the offset as a hexadecimal number, for example 1f400.` |
| Hex view, read error in a row | `The bytes here could not be read.` |
| Status line, hex view | `Hex view`, `{size}`, `Read-only` |

## Not in this task

These are from section 5 of the plan.

- Editable UTF-16, ANSI and mixed line endings; the crash test of the save; external-change reload and compare;
  the large-file mode (the task "Safe saving").
- Remote and peer files (their backends do not exist). Save as, and a new file from the editor.
- The Editor tab in a window of its own, and the open documents in the saved session.
- A match across line breaks. Highlighting inside Markdown code fences. A PowerShell grammar.
- Multiple cursors from commands, folding, LSP (the specification says "later").
- A full UI Automation text pattern for the editor. An undo for a folder replace. Recovery files.
- A preview pane that the user can resize.

## Parts that need the owner

- A Narrator run over the preview editor, the Editor tab, the sheets and the folder search panel.
- An installer run on a clean machine, to confirm the new license files and that the editor starts.
- A review of the syntax colours on the owner's display, in Liquid over a busy desktop.
