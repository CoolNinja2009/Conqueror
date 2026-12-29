# Code editor (milestone 10)

This note tells how the code editor works and what its limits are. The plan is
`docs/plans/m10-code-editor.md`. The strings of the interface are in `docs/notes/m10-wording.md` and, for the
parts of step 5, in the last section of this note.

## Parts

| Layer | Files | Contents |
| --- | --- | --- |
| Bare editor | `..\Bare\src\core\doc*.c` | The text view, the gutter, styled runs, the find bar, the minimap. |
| Editor core | `src/ed/` (library `conq_editor`) | The loader, the codecs, the line diff, the save, the file watch, the large-file reader, regular expressions (PCRE2), the folder search and replace, syntax (tree-sitter), the hex reader. It has no Bare, so the headless tests link it. |
| Editor UI | `src/ui_coder.c` | The documents, the preview pane, the Editor tab (the workspace), the save sheets, the symbol picker. |
| | `src/ui_coder_find.c` | The folder search panel, the review sheet and the result sheet. |
| | `src/ui_hex.c` | The hex view. |
| | `src/ui_bigtext.c` | The large-file view. |

All tree-sitter work and all `BareDoc` work is on the UI thread. The loader, the folder search, the folder
replace, the file watch and each large-file view each have one worker thread. They share data with the UI only through a `PlatLock` and atomic flags.
The app joins each worker before it ends.

## Limits

| Limit | Value | Where |
| --- | --- | --- |
| Largest file that opens as text | 16 MB (`ED_TEXT_MAX`). A larger file opens in the large-file view. | `src/ed/edfile.h` |
| Longest line; a longer line opens in the large-file view | 32,768 bytes (`ED_LINE_MAX`) | `src/ed/edfile.h` |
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
| Large-file view: bytes of a line for the screen, bytes of a copied line | 4,096 and 1 MB | `src/ed/edbig.h` |
| Large-file view: the index keeps one line start for each | 1,024 lines | `src/ed/edbig.h` |
| File watch: folders with a system watch; other folders are polled each 2 s | 62 | `src/ed/edwatch.c` |
| Replace all in the find bar: matches | 100,000 | `src/ui_coder.c` |

## Encodings

The loader (`edfile_classify`) finds the encoding in this order. The first rule that fits decides.

1. A BOM: UTF-8 with BOM, UTF-16 LE or UTF-16 BE.
2. No BOM and valid UTF-8 with no zero byte: UTF-8.
3. No BOM, an even size of 4 bytes or more, and many zero bytes on the odd (or the even) places in the first
   64 KB: UTF-16 LE (or BE) without BOM.
4. Else the system ANSI code page, when it is not 65001 (UTF-8).

A NUL character after the decode gives the hex view. The editor has no UTF-32.

The editor makes a document editable only when the decode is lossless. The loader decodes the bytes, encodes
the text again with the same code that the save uses, and compares the bytes. If they differ, the document is
read-only with "the editor can't keep the bytes of this file unchanged". Thus a load and a save with no change
give the same bytes. A lone surrogate in UTF-16 and an odd byte count give this result too.

The ANSI code page is the code page of the computer (`GetACP`). The same file can be ANSI on one computer and
read-only on another computer. When the code page is 65001, the editor has no ANSI encoding. A file that is not
UTF-8 then opens read-only, and `coder encoding ansi` and `coder reopen ansi` show a toast. A character that the
code page cannot store stops the save before the editor touches a file (see "Failure results" below).

The user can change the encoding of a document in the status line or with `coder encoding`. "Save with
encoding" changes the form of the next save. "Reopen with encoding" reads the file again with the chosen
encoding. It is not available while the document has changes, and it shows the toast "Save or close the changes
first."

## Line endings

- The loader splits the text at LF, CRLF and a lone CR. Bare gets the lines joined with LF, so Bare never sees
  a CR from the file.
- A file with one style has no map. The save writes that style between all lines. `new_eol` is the style for new
  lines: the most frequent style of the file, or CRLF for a file with no line ending.
- A file with mixed styles has an `EdEolMap`. It keeps the line ending and a hash for each line. The save
  matches the lines of the document to the map with a line diff (`src/ed/eddiff.c`). A matched line keeps its
  ending. In a changed block, the k-th new line gets the ending of the k-th old line. Other new lines get
  `new_eol`. The last line has no ending.
- **The limit of the map:** the save always writes the text of the document, and never old bytes of the file.
  The map only selects the line ending after each line. A wrong entry can change a line ending. It cannot lose
  or change text.
- `coder eol` (or the status line) sets one style for all lines. A change of the encoding or of the line
  endings marks the document as modified, also when the text is the same. A change that goes back to the format
  of the file on disk clears the mark.
- The diff is a trim of the common prefix and suffix, anchors of lines that occur once, and Myers with a limit
  of 1,024 steps. Past the limit, the lines of the block get their ending by position. 500,000 lines with 1,000
  edits take about 56 ms.

## Read-only rules

The loader classifies each file. A document can be saved when the decode is lossless (see "Encodings").

| Cause | Result |
| --- | --- |
| The attribute `RECALL_ON_DATA_ACCESS`, `RECALL_ON_OPEN` or `OFFLINE` | Online-only. The editor does not read the file, because a read downloads it. The hex view does not open it. |
| Larger than 16 MB, or a line longer than 32,768 bytes | The large-file view (read-only). |
| A NUL byte or a NUL character | The hex view. |
| The decode is not lossless | Read-only: the editor cannot keep the bytes unchanged. |
| The read-only attribute | Read-only. |
| More than one hard link | Read-only. A save would break the link. |
| A copy from an archive | Read-only. |
| A Compare document | Read-only: it is a comparison, not a file. |

## The save sequence

All writes go through `edfile_save_text` (a document) or `edfile_save_bytes` (a folder replace).

1. Make all bytes in memory first: the BOM, the lines in the encoding, and the line endings. If a character does
   not fit in the encoding (`ED_SAVE_ENCODING`) or the bytes are more than 16 MB (`ED_SAVE_TOO_LARGE`), stop.
   Nothing is written.
2. Open the target and get its final path. Save to the final path, so a symbolic link stays a link.
3. Stop if the target now has the read-only attribute or more than one hard link.
4. Compare the identity (volume and file id), the size and the written time with the values of the last read.
   If the file is not on the disk, stop with `ED_SAVE_GONE`. If a value is different, stop with
   `ED_SAVE_CHANGED`. The user can say yes (`force`), and then the save continues.
5. Make a temporary file in the same folder with `PLAT_CREATE_NEW`: `<name>.~conq-<pid>-<n>.tmp`. A long `<name>` is cut.
6. Write the bytes through a 64 KB buffer. Flush the file, close it and check its size.
7. Replace the target with `plat_replace_file`. The temporary file first gets the alternate data streams (the
   mark of the web), the attributes, the creation time and an ACL of its own (not only inherited entries) of the
   target. Then one rename with POSIX semantics replaces the target, also while a virus scanner has it open with
   delete sharing. `ReplaceFileW` is not atomic: in that case it renames the target to `<name>~RF<hex>.TMP`
   first, and a crash then leaves no file at the path. `ReplaceFileW` (without a backup) is used only when the
   rename fails: a volume that cannot do it, data that cannot be copied (compression, encryption), or a program
   that blocks the rename for more than 100 ms. A new file gets `plat_move`.
8. After success, read the new file data, mark the document as saved and keep the new map.

The save never writes into the original file directly. The disk has the old file or the new file, never a part
of one. The crash test kills a child process 20 times at random points of a save. After each kill, the file
had all of text A or all of text B, and never a mix. With `ReplaceFileW` only, 2 of 8 runs of this test had no
file at the path (a virus scanner had the file open). With the rename, 10 runs of 20 kills each passed.

### Failure results

After each failure the original bytes stay on the disk, the document stays modified and the text stays in the
editor. The editor never deletes a temporary file that a crash left, because it can have the only copy of the
text.

| Result | Cause | What the editor does |
| --- | --- | --- |
| `ED_SAVE_GONE` | The target is not on the disk. | Sheet "is no longer on the disk": `Save again` (makes the file again) or `Cancel`. |
| `ED_SAVE_CHANGED` | The identity, the size or the written time is different. | Sheet "changed on disk": Overwrite or Cancel. |
| `ED_SAVE_READ_ONLY` | The read-only attribute, or more than one hard link. | A toast with the reason. |
| `ED_SAVE_ENCODING` | A character does not fit in the encoding. | Sheet: `Save as UTF-8` or `Cancel`. `Cancel` puts the caret on the first character. Nothing is written. |
| `ED_SAVE_TOO_LARGE` | More than 16 MB. | A toast. Nothing is written. |
| `ED_SAVE_KEPT` | The replace failed and the target is gone (error 1176). | The editor renames the temporary file to the name of the target. If that fails, the temporary file stays and the toast gives its name. |
| `ED_SAVE_FAILED` | A folder that denies a new file, a disk that is full, a flush or a replace that fails. | A toast with the system reason. The temporary file is deleted. |

`tests/test_edfile.c` has a test for each result. It uses a failing write for a full disk, a deny entry for the
folder, and the fault points of `edfile_test_fault` (`ED_FAULT_WRITE`, `_FLUSH`, `_REPLACE`, `_REPLACE_GONE`,
`_STOP`). Each test compares the bytes of the original file after the failure.

## Changes on disk

`src/ed/edwatch.c` has one thread. It watches the folders of the open documents. It never reads file data and
never keeps a handle on a watched file.

- Each folder gets one system watch (62 folders at most). Other folders, and folders where the watch fails, are
  polled each 2 s. A notification for a watched file starts a read of the file data when the folder is quiet
  for 100 ms, or 1 s after the first change.
- The editor starts a check load when the identity, the size or the written time is different. If the hash is
  the same, only the data of the disk changes. When the check load fails (for example, the writer still has the
  file open without read sharing), the editor tries again after 1 s, then after 2 s, 4 s and so on, at most 30 s
  apart. The watch posts each state only one time, so without these tries the change stays unseen.
- A document without changes loads again by itself (at most once each second) and keeps its caret line. A
  document with changes shows the change bar: `Compare`, `Reload`, `Keep my changes`.
- **Reload** is one undo step. It replaces only the changed part of the text, so Ctrl+Z gives back the text of
  the user. **Keep my changes** copies the data of the disk, so the next save does not stop.
- Reload does not replace the text of a document with changes when the file on disk now opens read-only (the
  read-only attribute, a second hard link, or bytes that the editor cannot keep). Bare blocks Undo in a
  read-only editor, so the user could not get the text back. A toast tells it, and the change bar stays.
- **Compare** opens a read-only document `Compare: {name}` with a unified diff of the file on disk and the
  editor (3 lines of context). The lines `-`, `+` and `@@` have colours. In high contrast, the `-` lines are
  struck through. If the texts are too different (the diff passes its limit), the editor says so.
- A file that is gone shows the deleted bar: `Save again` (makes the file again) and `Close`. The editor finds a
  moved or renamed file by its file id, and shows the moved bar: `Use the new path` and `Keep the old path`. A
  file in the recycle bin counts as deleted. `Close` closes the document at the start of the next frame, because
  the frame still draws the document after the bar.
- A successful save of the editor cancels a check load that is in work. Thus the editor does not show a bar for
  its own save.
- The editor has no signal for the activation of the window. It checks all keys when the window gets an owner,
  and at most each 2 s while a document shows. The folder watch finds the changes between these checks.
- `coder reload` and `coder compare` do the same as the buttons.

## Preview pane

Every text file shows the editor in the preview pane (`src/ui_coder.c`, `ui_coder_preview_wants`).

- The name gives a class: text (a known extension, a known whole name such as `LICENSE`, or a name that starts
  with `.git`), binary (a known binary extension) or unknown. The content decides the result. The editor reads the
  first 16 KB (`edfile_sniff`, `ED_LOAD_SNIFF`) and the verdict is text or binary. A cache of 128 entries keeps
  the verdict, with the path, the size and the written time as the key.
- A text name shows the empty editor frame with the file name at once. An unknown name shows a blank pane, and the
  classic preview after 150 ms if the content is binary. The pane shows no large icon for a text file.
- The full load starts 120 ms after the focus stops. `Opening "{name}"` shows 300 ms after the focus change.
- The editor reads the two neighbours of the focus in advance (at most two requests), so the arrow keys are fast.
- A large file shows the read-only large-file view in the pane (see below).
- An archive entry shows the editor when its copy is ready. An entry larger than 16 MB gets no copy and keeps the
  classic preview.
- `CONQUEROR_PREVIEW_LOG=<file>` logs each state change (see `README.md`).

## Large-file mode

A file larger than 16 MB, or with a line longer than 32,768 bytes, opens read-only in the large-file view
(`src/ui_bigtext.c`, `src/ed/edbig.c`). A binary file still opens in the hex view. The preview pane shows the same
read-only view (`ui_big_draw_preview`), with no tool row. "Open in editor" moves the view to the workspace. The pane
shows the notice `"{name}" is {size}. It opens read-only in the editor.` only when the view cannot start.

- One worker for each view finds the encoding in the first 64 KB and reads the file in parts of 1 MB. It keeps
  the start of each 1,024th line, and it counts LF, CRLF and CR. The scroll range grows during the scan, and the
  status line shows `Reading lines: {percent} %`.
- The worker serves line requests (64 KB blocks, a cache of 16 blocks) before it does index work. It opens and
  closes the file for each read, so a rename or a delete is possible while the view is open.
- A row shows at most 4,096 bytes of a line. The full length is known. A row that is not read yet shows an
  ellipsis and draws again when the worker has it.
- The tools are `Go to line`, `Find` (with `Match case`), `Next`, `Stop` and `Show in hex view`. Find is a
  plain forward search in the encoding of the file. Ctrl+C copies the line that has the focus (1 MB at most).
- A change on disk shows the bar `"{name}" changed on disk.` with `Reload`. Reload makes a new index. The
  view has no deleted bar and no moved bar.
- Close stops the worker and cancels its I/O. It takes less than 1 ms.
- The measured times are in the work log.

## Leftovers that this task fixed

| Review item | What changed |
| --- | --- |
| (a) Symbol picker | The picker opens at once and shows "Reading the symbols…". The parse, then the collection of the symbols (`edsyntax_scan_step`), runs in each frame for 8 ms in all, until it ends or 10 s pass. Escape closes the picker. A 2 MB C file with 4,096 symbols: no frame build over 8.3 ms when the parse is complete, and 12.3 ms at most when the picker opens during the parse. |
| (b) Replace all in the find bar | It is all or nothing. It changes nothing when a replacement is not valid (for example `$5` with one group), when a search stops at its limit (3,000 ms), or when there are more than 100,000 matches. The find bar tells the reason. |
| (c) Folder replace and open documents | The job uses a set of the open documents that it checks three times: before the read, after the read (by file identity) and before the save. It has no fixed limit, and it finds a document that has the file through a short name or a hard link. |
| (d) Invalid replacements | In a folder replace, a replacement that is not valid, or a pattern that stops at a limit, fails the whole file. The file is not written. The review sheet shows the error, and Run is off. |

Open: `edsyntax_symbols` takes about 55 ms in one frame for 4,096 symbols. It must work over several frames.

## Folder search and replace

The panel (`Ctrl+Shift+F` or `:coder folder [folder]`) searches the folder and its subfolders on a worker thread.

- The search does not follow junctions or symbolic links (name-surrogate reparse points). It does not leave the
  folder.
- It does not read: online-only files, files larger than 16 MB, files with a NUL byte in the first 8 KB, files
  that are not valid UTF-8, and hidden or system items when "show hidden" is off. It counts them as skipped. Thus
  it does not read UTF-16 or ANSI files (the editor opens them, but the folder search does not). ripgrep reads them, so the counts of the two tools are the same only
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
  changes"). It compares the paths without case and the file identity, so a short name or a hard link is found.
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
| Panel, folder not found | `"{folder}" isn't a folder.` |
| Panel, no folder | `Enter the folder to search.` |
| `:coder folder` with a word that is not a folder | `Name a folder to search.` |
| Review sheet | `Find: {query}`, `Replace with: {text}`, the list `Files`, the rows `Before` and `After` |
| Result sheet, while it runs | `Replacing in {files} files`, `{done} of {files} files are done.`, `Stop` |
| Result sheet, at the end | `Replaced {matches} matches in {files} files.`, `{count} files were skipped.`, `{count} files failed.`, `The replace stopped before the end.`, `Close` |
| Result rows (more) | `Waiting`, `Not changed: the replace stopped`, `Failed: there isn't enough memory` |
| Replace did not start (toast) | `The replace didn't start: {reason}.` |
| Picker field | `Enter part of the name` |
| Picker, nothing found | `Nothing matches` |
| Picker, names for screen readers | `Go to symbol`, `Symbols of "{name}"`, `Symbols` |
| Hex view buttons | `Previous`, `Next`, `Go` |
| Hex view field | `Offset (hexadecimal)` |
| Hex view range | `Bytes {from} to {to} of {size}` (hexadecimal offsets) |
| Hex view, empty file | `The file is empty.` |
| Hex view, bad offset | `Enter the offset as a hexadecimal number, for example 1f400.` |
| Hex view, read error in a row | `Couldn't read these bytes.` |
| Status line, hex view | `Hex view`, `{size}`, `Read-only` |

## Recovery of unsaved text

`src/ui_coder_recover.c` and `src/ed/edrecover.c` write a copy of each changed document into the folder `recover` of the
state folder, about one second after the last edit. A copy never goes next to the file. After a crash or a restart the text
comes back as a changed document. Only a save by the user writes it to the file. The copy goes away after a save, or when
the user closes the document without a save.

## Completion and language servers

- `src/ed/edwords.c` finds the words of the open documents. The list also has the symbols of tree-sitter.
- `src/ed/edlsp.c` has one thread for each server. It starts the program, reads and writes its pipes, and stops it. The UI thread
  only takes finished answers, so a server that stops or hangs never blocks a frame.
- The app looks for a server in `PATH` and in the usual folders for tools. It never uses a program from the project, and it
  installs nothing. A server starts only after the user trusts the folder (`:coder trust`).
- A question goes to a server only when the server has the text of now. Above 2 MB the server gets no text.
- A path from a server must be on a drive, and a rename must stay in the trusted folder without "..". Windows sends the name of
  the user to each other computer that a path names.
- A rename stops when the server had an older text of an open document, or when a place in a file on the disk doesn't have the
  old name. The server gets a message about each file that Conqueror wrote.
- A rename shows a review first. Files that are open change in the editor. Other files go through the safe save.

## Folds, bookmarks, two documents

- `edsyntax_folds_*` finds the folds and the heads of blocks in small steps. A language without a grammar uses the indent.
- `src/ui_coder_fold.c` has the folds, the lines that stay at the top, and the bookmarks (setting `coder.bookmarks`).
- Bare draws the folds, the notes on lines and the pins (`BareFold`, `BareLineNote`, `BareEditor.pins`).
- The second document of `:coder split` shows text only. The preview of a Markdown document takes the same place.

## Actions at a save

`src/ed/edconfig.c` reads `.editorconfig` files. The editor uses `indent_style`, `indent_size`, `tab_width`,
`trim_trailing_whitespace` and `insert_final_newline`. It ignores `charset` and `end_of_line`, because the safe save keeps
those of the file. The three switches (`:coder format-on-save`, `trim-on-save`, `newline-on-save`) are off at first. A value in
`.editorconfig` wins over the last two. These actions are edits before the save, so Undo takes them back. The save itself did
not change.

## Git blame, Markdown preview, Run file

- `src/ui_coder_blame.c` asks Git for one line, when the caret stays in it for 0.35 seconds (`:coder blame`, on at first).
  `edmarks_base_line` gives the line in the last commit. A problem from a server on the same line hides the text.
- `src/ed/edmd.c` reads the usual forms of Markdown, not all of CommonMark. `src/ui_coder_md.c` draws only the blocks near the
  view. It loads no pictures. A link opens only after a click: a web or mail address, or a file with a relative path.
- `git blame` runs with `--no-textconv` and `--no-lazy-fetch`, so a repository can't start a program and nothing is downloaded.
- Run file (F5) saves the document, finds the program for the extension in `PATH`, and types one line into the terminal. A
  document from an archive does not run. Rules, scripts and plugins cannot call `:coder` commands. If a program waits for input
  in the terminal, it gets the line, because the terminal cannot know this.
- A line for the terminal must not start with `Escape` and `P`. A terminal reads this as the start of a control string.

## New keys and commands

| Command | Key |
| --- | --- |
| `:coder new`, `save-as`, `save-all` | Ctrl+N, Ctrl+Shift+S |
| `:coder complete`, `info` | Ctrl+Space, Ctrl+Shift+Space |
| `:coder next-problem`, `previous-problem`, `problems` | F8, Shift+F8 |
| `:coder definition`, `references`, `back` | F12, Shift+F12, Alt+Left |
| `:coder rename`, `format` | F2, Alt+Shift+F |
| `:coder fold`, `unfold`, `fold-all`, `unfold-all` | Ctrl+Shift+[, Ctrl+Shift+] |
| `:coder bookmark`, `next-bookmark`, `previous-bookmark`, `bookmarks` | Ctrl+F2, Alt+F2, Alt+Shift+F2 |
| `:coder split`, `preview`, `run` | Ctrl+\, Ctrl+Shift+V, F5 |
| `:coder trust`, `sticky`, `blame`, `format-on-save`, `trim-on-save`, `newline-on-save` | |

`tools/test_editor.py <build folder> [case]...` tests these parts in the hidden app. The names of the cases are the names of its
functions.

## Not in this task

These are from section 5 of the plan.

- Editing in the large-file view, UTF-32, and a deleted bar or a moved bar for the large-file view.
- A save off the UI thread. The save of a document runs on the UI thread, so a very slow disk blocks the window.
- Remote and peer files (their backends do not exist).
- The Editor tab in a window of its own, and the open documents in the saved session.
- A match across line breaks. Highlighting inside Markdown code fences. A PowerShell grammar.
- Multiple cursors from commands.
- A full UI Automation text pattern for the editor. An undo for a folder replace.
- A preview pane that the user can resize.

## Parts that need the owner

- A Narrator run over the preview editor, the Editor tab, the sheets and the folder search panel.
- An installer run on a clean machine, to confirm the new license files and that the editor starts.
- A review of the syntax colours on the owner's display, in Liquid over a busy desktop.
