# Plan: Milestone 10, safe saving

Task: the task list, Milestone 10, "Safe saving: preserved encoding, BOM and line endings, `ReplaceFileW` atomic save,
external-change detection, large-file mode", and the four leftovers of the editor review (section 2.9).
Specification: PRODUCT_SPEC.md, "Code editor", third paragraph ("The editor must never damage a file. ..."), and
milestone 10 of the delivery order ("Exit when encoding, BOM and line endings survive a round trip on a fixture set
and a crash during save leaves the original intact").
Earlier plan: `docs/plans/m10-code-editor.md` (do not change it). Its section 2.10 gives the seams that this plan
uses.
Fixtures: `tools/make_text_fixture.ps1` writes the fixture folder and `expected.json`. Do not change the script.

Rules for each step: change only the files that the step names. Make small, exact edits. Read a file again
immediately before you edit it. Do not commit. Use the build folder `build-m10-editor` only. Another workflow
(m11-lua-scripts) edits `CMakeLists.txt`, `src/ui_commands.c`, `src/ui_cmdline.c`, the work log and the task list
at the same time: make the smallest possible edits there. Put new editor sources and tests in
`cmake/editor.cmake` when possible. Use fixture folders under `%TEMP%` only. Start Conqueror only with
`CONQUEROR_STATE_DIR` set to a folder under `%TEMP%`, and close it by its process id.

## 1. What exists now

- `src/ed/edfile.c` classifies the bytes (`edfile_classify`), reads files on one loader thread (`edload_*`) and
  saves through a temporary file and `plat_replace_file` (`save_with`, `edfile_save_lines`, `edfile_save_bytes`).
  The save already stops on the read-only attribute, on more than one hard link and on a change of size or written
  time. After a failed replace that removed the target, it renames the temporary file or keeps it (`ED_SAVE_KEPT`).
- Only valid UTF-8 with one line-ending style can be saved. UTF-16 (`ED_RO_ENCODING`), bytes that are not UTF-8
  (`ED_RO_ENCODING`), mixed line endings and CR-only files (`ED_RO_EOL`) open read-only. UTF-16 needs a BOM.
- `produce_lines` writes "\r\n" for CRLF and "\n" for all other styles. The loader gives Bare the UTF-8 bytes with
  their CR bytes. Bare splits at LF and removes a CR before an LF. A lone CR stays inside a line.
- A file above `ED_TEXT_MAX` (16 MB) is `ED_KIND_TOO_LARGE`, and a line above `ED_LINE_MAX` (32,768 bytes) gives
  `ED_KIND_HEX`. Both show a notice and the hex view.
- There is no watch of open files. `ui_coder_reload` reads a file again only after a folder replace.
- `src/ui_coder.c`: `EdDoc`, `adopt`, `save_doc`, the sheets (`SHEET_CHANGED` has Overwrite and Cancel), the status
  line, `picker_open` (it loops on `bare_time()`, which does not change in a frame), and the find bar's
  `BareFinder` (`f_prepare` sets a 250 ms limit on `F.re`; `f_replace` returns -1 on an error).
- `..\Bare\src\core\doc.c`: `bare__doc_replace_all` makes the matches with `bare__doc_find_all` (cached, cut at
  `MATCH_MAX` 100,000 or by the finder's time limit) and skips each replacement that returns -1. No message.
- `src/ui_coder_find.c` `run_job` copies at most `ED_DOCS_MAX + 2` paths of documents with changes into the
  replace job. The job compares paths only, and only at its start.
- `src/ed/edsearch.c` `replace_bytes`: `if (k < 0) break;` leaves the rest of the line without a message.
- Platform: `plat_text.h` converts UTF-8 and UTF-16 only. `plat_watch.h` watches folders (`fs.c` shows the thread
  pattern with a stop event and `plat_wait_any`). `plat_proc.h` has `plat_proc_start` and `plat_proc_kill`.
  `plat_file.h` has `plat_path_info`, `plat_same_file`, `plat_replace_file`, `plat_volume_root`, `plat_zone_id`.
- `cmake/editor.cmake` builds `conq_editor` (`src/ed/*.c`) and lists the tests that link it
  (`conq_editor_tests`). The `foreach` list of test names is in `CMakeLists.txt`.

## 2. Design decisions

### 2.1 The main rule for data safety

1. The save always writes the text of the document. It never copies old bytes of the file into the new file.
   The line-ending map (section 2.3) only selects the line ending after each line. A wrong map entry can change
   a line ending, but it cannot lose or change text.
2. The editor makes a document editable only when the decode is lossless: the encoder gives back the same bytes
   for each line. The loader proves this for each file with the same line-by-line code that the save uses. If the
   proof fails, the document is read-only (`ED_RO_ENCODING`).
3. The save never writes into the original file. It writes a temporary file in the same folder, flushes it,
   checks its size and replaces the target with `plat_replace_file` (`ReplaceFileW`). On any failure the original
   stays, the document stays modified, and the user's text stays in the editor.
4. The save never overwrites a file that changed on disk, or recreates a file that was deleted, without a
   question to the user.
5. The folder replace never writes a file that is open in the editor with changes that are not saved.

### 2.2 Encodings (`src/ed/edfile.h`, `src/ed/edtext.c`)

`EdEncoding` gets `ED_ENC_ANSI`. `EdFileInfo` gets `uint32_t code_page` (the system ANSI code page for
`ED_ENC_ANSI`, else 0) and `EdEol new_eol` (section 2.3).

Detection order in `edfile_classify` (a pure function, as now; the code page comes from the caller):

1. BOM EF BB BF: UTF-8 with BOM. BOM FF FE: UTF-16 LE. BOM FE FF: UTF-16 BE. (No UTF-32 support: FF FE 00 00
   stays UTF-16 LE and gives U+0000, thus the hex view.)
2. No BOM, valid UTF-8 (the present `utf8_seq` check): UTF-8.
3. No BOM, even length of 4 bytes or more, and in the first 64 KB at least 40 % of the odd bytes are 0 and at
   most 5 % of the even bytes are 0: UTF-16 LE without BOM. The mirror rule gives UTF-16 BE without BOM. Then the
   full check of step 5 applies. (The fixture `encoding\utf16le-no-bom.txt` expects text, not the hex view.)
4. Else: ANSI with the system code page, when that code page is not 65001 (UTF-8).
5. A NUL character (U+0000 after the decode) gives `ED_KIND_HEX`, as now.
6. Lossless check (rule 2.1.2): UTF-16 with a lone surrogate, an odd byte count, or ANSI bytes that do not come
   back the same after decode and encode give `ED_RO_ENCODING`. The document then opens read-only, as now.

New platform functions (`src/plat/plat_text.h`, `src/plat/win/text.c`):

```c
uint32_t plat_ansi_code_page(void);                                  /* GetACP */
/* Bytes in code page cp to UTF-16 (MB_ERR_INVALID_CHARS). Same return rules as plat_utf8_to_utf16. 0 on an
 * invalid byte sequence. */
int plat_cp_to_utf16(uint32_t cp, const char *s, int len, wchar_t *out, int cap);
/* UTF-16 to code page cp with WC_NO_BEST_FIT_CHARS. *lossy is true when a character has no form in cp (the
 * default character was used). out NULL: the length that the result needs. */
int plat_utf16_to_cp(uint32_t cp, const wchar_t *w, int len, char *out, int cap, bool *lossy);
```

The codec (new `src/ed/edtext.c`, declarations in `edfile.h`): `ed_decode_line` and `ed_encode_line` for one
line in each encoding (UTF-16 through `plat_utf8_to_utf16`, a byte swap for BE; ANSI through UTF-16 and the
functions above). The loader and the save use the same two functions. A line that has a character which the
encoding cannot store stops the save with the new result `ED_SAVE_ENCODING`, and the out data names the line
and the byte column of the first such character. Nothing is written.

The ANSI code page is a property of the machine. A file saved as ANSI on a machine with code page 1252 can open
as read-only on a machine with code page 932. This is correct: the round-trip check decides.

### 2.3 Line endings (`src/ed/edtext.c`, `src/ed/eddiff.c`)

- The loader splits the text at LF, CRLF and a lone CR. It gives Bare the lines joined by "\n" only. Bare thus
  never sees a CR byte from the file. `longest_line` in `edfile_classify` uses the same split. A CR-only file is
  then normal text and saves back as CR.
- `info->eol` stays `ED_EOL_NONE`, `LF`, `CRLF`, `CR` or `MIXED`. `info->new_eol` is the line ending for new lines:
  the most frequent style of the file; CRLF for a file with no line ending.
- One style: no map. The save writes `info->eol` between all lines (as `produce_lines` now, plus CR).
- Mixed: the loader also makes an `EdEolMap` (new type in `edfile.h`):

  ```c
  typedef struct EdEolMap {          /* only for a file with mixed line endings */
      int count;                     /* lines, as the editor splits them */
      uint8_t *eol;                  /* the ending after each line: ED_EOL_LF, CRLF or CR; ED_EOL_NONE for the last */
      uint64_t *hash;                /* ed_hash of the UTF-8 text of each line */
  } EdEolMap;
  ```

  `EdLoad` gets `EdEolMap *map` (owned; `edload_free` frees it). `EdDoc` keeps it.
- The save of a mixed document matches the present lines to the map with a line diff (new `src/ed/eddiff.c`,
  section 2.4) over the line hashes:
  - A matched line gets its old ending. When its old ending was `NONE` (it was the last line) and it is not the
    last line now, it gets `new_eol`.
  - In a changed block, the k-th new line gets the ending of the k-th old line of the block, when that line
    exists and its ending is not `NONE`. Other new lines get `new_eol`. Thus an edit inside a line keeps its
    ending, and a new line gets the usual style.
  - The last line never has an ending. (A file that ends with a line break has an empty last line.)
  - After a successful save, the map holds the endings and hashes of the lines that the save wrote. The next save
    compares with that.
- The command `coder eol` (section 2.8) changes all lines to one style. It frees the map and sets `info->eol`.
- Undo works because the diff compares content, not edit history.
- A line that the user pastes with a lone CR inside keeps that CR as text. The save writes it as it is.

### 2.4 Line diff (`src/ed/eddiff.c`, `src/ed/eddiff.h`)

One module for the line-ending map and for Compare (section 2.6). No Bare, no Windows.

```c
typedef struct EdDiffOp { int kind; int a, an, b, bn; } EdDiffOp;   /* ED_DIFF_SAME, ED_DIFF_CHANGE: a[a..a+an) -> b[b..b+bn) */
/* Compares two lists of line hashes. Returns the number of ops (heap array in *ops), -1 on no memory. */
int  eddiff_lines(const uint64_t *a, int an, const uint64_t *b, int bn, EdDiffOp **ops);
```

Algorithm: remove the common prefix and suffix. In the middle, take the lines that occur one time in each side
as anchors and keep the longest increasing chain of them (patience). Between two anchors, run Myers with a limit
of 1,024 edit steps. Past the limit, pair the lines of that gap by position. The result is always a valid
cover of both sides. Time on 500,000 lines with 1,000 scattered edits: target below 100 ms (measure it in the
test and write the number in the work log).

### 2.5 Save (`src/ed/edfile.c`)

Replace `edfile_save_lines` with:

```c
typedef struct EdSaveArgs {
    const EdText *text;
    EdEolMap **map;          /* in: the map of the last read or save (NULL: one style); out: the new map */
    bool force;              /* also when the file changed on disk, or is gone (the user said yes) */
    PlatErr err;             /* out: the system error, or PLAT_ERR_SUCCESS */
    int bad_line, bad_col;   /* out, ED_SAVE_ENCODING: the first character that the encoding cannot store */
} EdSaveArgs;
EdSave edfile_save_text(const PlatChar *path, EdFileInfo *info, EdSaveArgs *a);
```

`edfile_save_bytes` stays (the folder replace uses it). The sequence of `save_with` stays, with these changes:

- Step 2 (read-only attribute, hard links) stays. Both stay read-only reasons at open time too.
- Step 3, the change check: compare the identity (volume and id), the size and the written time with
  `info->disk`. A target that is gone gives the new `ED_SAVE_GONE` (not `ED_SAVE_CHANGED`). With `force`, both
  continue. (A file that another editor saved through its own rename has a new id: that is a change.)
- Step 5, the producer: the BOM of the encoding (UTF-8 EF BB BF, UTF-16 LE FF FE, UTF-16 BE FE FF) when
  `info->bom`, then each line through `ed_encode_line` and its ending from section 2.3, encoded too (UTF-16 line
  endings are two bytes each). The size limit `ED_TEXT_MAX` applies to the bytes written.
- New fault points for tests only: `void edfile_test_fault(EdFault kind, uint64_t after_bytes)` with
  `ED_FAULT_NONE`, `ED_FAULT_WRITE` (the write fails with `PLAT_ERR_DISK_FULL` after `after_bytes`),
  `ED_FAULT_FLUSH`, `ED_FAULT_REPLACE` (the replace returns `PLAT_ERR_ACCESS_DENIED` and does nothing),
  `ED_FAULT_REPLACE_GONE` (the replace deletes the target and returns error 1176,
  `ERROR_UNABLE_TO_MOVE_REPLACEMENT`; add `PLAT_ERR_UNABLE_TO_MOVE_REPLACEMENT` to `src/plat/plat_base.h` with
  the other `PLAT_ERR_` values; this tests the path to `ED_SAVE_KEPT` and the rename of the temporary file), `ED_FAULT_STOP` (return after the flush and before the replace, and leave the
  temporary file, as a crash would). The fault is one global for the process; it resets after one save. The
  product code never calls it.
- On success, `info->disk` gets the new `plat_path_info`, `info->hash` the hash of the written bytes, and `*map`
  the new map (mixed only).
- A temporary file that a crash left ("<name>.~conq-<pid>-<n>.tmp") stays on the disk. It can hold the only copy
  of the user's text. The editor does not delete it.

### 2.6 External changes (`src/ed/edwatch.c`, `src/ed/edwatch.h`, `src/ui_coder.c`)

`EdWatch`: one thread, the pattern of `fs.c` (a stop event, a control event, `plat_wait_any`).

```c
EdWatch *edwatch_start(void (*wake)(void *user), void *user);
void     edwatch_stop(EdWatch *w);
void     edwatch_set(EdWatch *w, uint32_t key, const PlatChar *path);   /* path NULL: forget the key */
void     edwatch_check_all(EdWatch *w);                                 /* stat every key now (window activated) */
typedef struct EdWatchEvent {
    uint32_t key;
    bool exists;                  /* the path still names a file */
    PlatFileInfo now;             /* when exists */
    PlatChar *moved_to;           /* heap or NULL: the same file id now has this path (rename or move) */
} EdWatchEvent;
int      edwatch_take(EdWatch *w, EdWatchEvent *out, int cap);   /* free moved_to with free() */
```

- The thread groups the keys by folder and keeps one `plat_watch_items_start` per folder (not the subtree;
  `FILE_NAME | SIZE | WRITE | ATTRIBUTES`; 16 KB buffer). It can wait on 62 folders at most. It polls the
  folders past that limit, and the folders where the watch fails (network drives), every 2 seconds.
- After an event in a folder, it waits 100 ms for more events, then stats every key of that folder with
  `plat_path_info(path, false)`. It posts an event only when the result differs from the last result for that key.
- When the path is gone, it looks for the file id: a `RENAMED_NEW` name of the same batch with the same id, else
  the new `plat_path_from_id` (below). A path inside `\$Recycle.Bin\` counts as deleted.
- The thread never reads file data. It never holds a handle on a watched file.

New platform function (`src/plat/plat_file.h`, `src/plat/win/file.c`):

```c
/* The present path of the file with this 128-bit id on the volume that holds on_volume (OpenFileById with
 * ExtendedFileIdType, then GetFinalPathNameByHandleW). False when there is no such file. */
bool plat_path_from_id(const PlatChar *on_volume, const uint8_t id[16], PlatChar *out, int cap);
```

The UI (`src/ui_coder.c`) watches each text document and each large-file view with a path (not archive copies
`ED_RO_COPY`, not Compare documents). It takes the events in each frame:

1. Same identity, size and written time as `info->disk`: nothing.
2. Other size, written time or identity: request a check load with the loader (a second ticket on the document,
   `check_ticket`). When it comes:
   - Same hash as `info->hash`: copy the new disk data into `info->disk`. Nothing shows. (This also handles the
     events of the editor's own save.)
   - The document has no changes: reload it automatically. Keep the caret line and the scroll line. Announce
     `"{name}" changed on disk. The editor shows the new text.` A file that changes many times reloads at most one
     time each second.
   - The document has changes: show the change bar (below). Keep the load result for Reload and Compare.
3. Gone, no new path: show the bar `"{name}" is no longer on the disk.` with `Save again` and `Close`. `Save again`
   saves with `force`, so the file is made again at the same path.
4. Gone, with a new path: show `"{name}" was renamed or moved to "{path}".` with `Use the new path` and
   `Keep the old path`. `Use the new path` changes `d->path` and the name, and sets the watch again.

The change bar is a row above the editor in the workspace, and a compact row in the preview pane. Text:
`"{name}" changed on disk. Your changes are not saved.` Buttons: `Compare`, `Reload`, `Keep my changes`.

- `Reload` selects all text and inserts the disk text with `bare_doc_insert` (one undo step), then calls
  `bare_doc_mark_saved` and takes the new `EdFileInfo` and map. Ctrl+Z thus gives back the user's text, which is
  then "modified" again. The user's text is never lost.
- `Keep my changes` copies the new disk data (identity, size, written time, hash) into `info->disk` and hides the
  bar. The next save then writes without the changed-on-disk sheet. It keeps the old map: the diff still matches.
- `Compare` opens a Compare document: a read-only document named `Compare: {name}` with a unified diff (`---` the
  file on disk, `+++` the editor, three lines of context, `@@ -a,b +c,d @@` headers), made with `eddiff_lines`.
  The colours of its `-` and `+` lines come from the spans hook that the syntax colours use. It has no path, no
  watch and no save. Close it as any document.
- The save sheet (`SHEET_CHANGED`) stays as the last guard. It gets a variant for `ED_SAVE_GONE`.

Bare must give a way to know that the window became active again, for `edwatch_check_all`. If Bare has none, use
a check every 2 seconds while the window shows a document, and write this in the work log. Do not change Bare for
this.

### 2.7 Large-file mode (`src/ed/edbig.c`, `src/ed/edbig.h`, `src/ui_bigtext.c`)

- `ED_KIND_TOO_LARGE` (above `ED_TEXT_MAX`) and a line above `ED_LINE_MAX` (now `ED_KIND_LARGE_LINE`, no longer
  `ED_KIND_HEX`) open in the large-file view: read-only text, never in a `BareDoc`. Binary files keep the hex
  view. `ED_TEXT_MAX` stays 16 MB.
- `EdBig` has one worker thread for each view:
  - It reads the first 64 KB and finds the encoding with the rules of section 2.2 (on the sample only).
  - It builds a sparse line index: the byte offset of each 1,024th line start, with the split of section 2.3.
    It reads 1 MB parts and checks a cancel flag between parts. It publishes the bytes read and the lines found.
  - It serves block requests (64 KB) before index work. The UI asks for a block and draws "…" rows until the wake
    comes. A cache keeps 16 blocks. The worker opens the file for each read and closes it again, as `edhex` does,
    so no handle blocks a rename.
  - Find: a plain text search forward from a line (match case on or off for ASCII letters), in the encoding of
    the file, with progress and Stop.
- `edbig_line(b, line, out, cap, &full_len)` gives the UTF-8 text of a line, at most 4,096 bytes for display
  (the row shows "…" at the cut). Lines that the index does not reach yet are not known: the scroll range grows
  while the scan runs.
- `src/ui_bigtext.c` (the style of `src/ui_hex.c`): virtual rows with line numbers in the editor font, the status
  line (encoding, line endings when known, `Read-only: the file is larger than 16 MB.` or
  `Read-only: the file has a line longer than 32 KB.`), a `Go to line` field, a find field with `Next` and
  `Stop`, and `Show in hex view`. Ctrl+C copies the line that has the focus (at most 1 MB).
- The preview pane shows a notice for a large file: `"{name}" is {size}. It opens read-only in the editor.` with
  `Open in editor`.
- Target: the first rows of the 500 MB fixture show within 100 ms of the open, and no frame takes more than
  16 ms during the index scan.

### 2.8 Status line and commands

Status line items (workspace and large view): encoding (`UTF-8`, `UTF-8 with BOM`, `UTF-16 LE`, `UTF-16 BE`,
`UTF-16 LE without BOM`, `UTF-16 BE without BOM`, `ANSI ({code page name})`), line endings (`CRLF`, `LF`, `CR`,
`Mixed ({new_eol})`). Each item of a text document is a button that opens a Bare menu with the choices. Each
choice calls `ui_cmd` with the argument. Code page names: a small table in `ui_coder.c` (874, 932, 936, 949,
950, 1250 to 1258), else `code page {n}`.

New rows in `src/ui_commands.c` (ids in `src/ui_commands.h`; `CMD_ARG_CHOICE`):

| Id | Words | Title | Arguments |
| --- | --- | --- | --- |
| `UC_CODER_ENCODING` | `coder encoding` | Save with encoding | `encoding`: utf-8, utf-8-bom, utf-16le, utf-16be, ansi (optional: no argument opens the menu) |
| `UC_CODER_REOPEN` | `coder reopen` | Reopen with encoding | `encoding`: the same list (optional) |
| `UC_CODER_EOL` | `coder eol` | Line endings | `eol`: crlf, lf, cr (optional) |
| `UC_CODER_RELOAD` | `coder reload` | Reload from disk | |
| `UC_CODER_COMPARE` | `coder compare` | Compare with the file on disk | |

- `coder encoding` and `coder eol` change `EdFileInfo` and set a new flag `d->format_changed`. `modified(d)` in
  `ui_coder.c` becomes `bare_doc_modified || format_changed`, so all three save guards also protect a change of
  encoding or line endings. A save clears the flag.
- `coder reopen` works only on a document without changes (else the toast
  `Save or close the changes first.`). It asks the loader with a forced encoding (new `edload_request_as`). A
  decode that is not lossless opens read-only.
- `coder reload` on a document with changes does the `Reload` of section 2.6 (one undo step).
- `ED_SAVE_ENCODING`: a sheet `"{name}" has characters that {encoding} cannot store. The first one is on line
  {line}.` with `Save as UTF-8` and `Cancel`. Cancel moves the caret to that character. Nothing is written.

### 2.9 Leftovers of the editor review

(a) **Symbol picker.** `picker_open` no longer loops. The picker opens at once with the row `Reading the
symbols…`. Each frame calls `edsyntax_work(d->syn, &d->text, 8.0)` until it returns false, then fills the list.
A real clock (`plat_ticks_ms`) limits the wait to 10 seconds; after that the toast
`The symbols are not ready. Try again.` closes the picker. Escape closes it at any time.

(b), (d) **Replace in the document** (a Bare change, in `..\Bare`):

- New flag `BARE_FIND_REPLACING = 8`. `bare__doc_replace_all` (and `bare__doc_replace_one`) call `prepare` with
  `flags | BARE_FIND_REPLACING` and always search again (they do not use the cached matches).
- New last member of `BareFinder`: `const char *(*failed)(void *user)`. It can be NULL. After the search and after
  all replacement texts are made, Bare calls it. A non-NULL text means: replace nothing.
- Replace all is all or nothing: when `failed` gives a text, when a replacement returns -1, or when the matches
  reached `MATCH_MAX`, Bare replaces nothing, puts the reason in `find_error` (the find bar shows it) and
  announces it. Defaults when `failed` is NULL: `The replacement is not valid. Nothing was replaced.` and
  `There are more than 100,000 matches. Nothing was replaced.`
- Conqueror `f_prepare`: the cache key ignores `BARE_FIND_REPLACING`. With the flag, it clears `F.slow` and sets
  a limit of 3,000 ms; without it, 250 ms as now. `f_replace` keeps the PCRE2 error text (new
  `edregex_error(re, buf, cap)` in `edsearch.h`, from `pcre2_get_error_message`). `f_failed` returns
  `The pattern is too slow. Nothing was replaced.` after a limit, or `The replacement is not valid: {reason}.
  Nothing was replaced.` after a substitute error.

(c), (d) **Folder replace** (`src/ed/edsearch.c`, `src/ed/edsearch.h`, `src/ui_coder_find.c`, `src/ui_coder.c`):

- New `EdOpenSet` in `edsearch.h`: a locked list of (path, volume, file id) entries. The UI owns it; the job
  keeps a pointer. `edopenset_put(set, entries, n)` replaces the content; `edopenset_has(set, path, info)` checks
  the path (case-insensitive) or the identity. `EdReplaceSpec` gets `EdOpenSet *open` in place of
  `open_paths`/`open_count`. No fixed array, no cap.
- The UI puts all documents with changes (workspace and preview) into the set when the job starts, and again in
  each frame when the set of modified documents changes (a cheap signature over uid and `modified`).
- The worker checks the set before it reads a file and again immediately before `edfile_save_bytes`, with the
  identity from its read. A file in the set gets `ED_REPL_SKIP_OPEN`. A document that gets its first change in
  the short time after the second check sees the external change (section 2.6), and its save asks first: no text
  is lost.
- `replace_bytes`: a substitute error or a match limit (`edregex_stopped`) fails the whole file
  (`ED_REPL_FAILED`, new field `EdReplaceResult.why`: `ED_WHY_REPLACEMENT` or `ED_WHY_SLOW`). Nothing is written
  to that file. The result sheet shows `Failed: the replacement is not valid` or
  `Failed: the pattern is too slow`.
- The review sheet makes the text after with the same substitute. If it fails, the sheet shows
  `The replacement is not valid: {reason}` and Run is off.

### 2.10 Wording (add to `docs/notes/m10-wording.md`, section "Safe saving")

| Where | Text |
| --- | --- |
| Read-only, encoding (replaces the old string) | `Read-only: the editor cannot keep the bytes of this file unchanged.` |
| Save failed reason, encoding | `the editor cannot keep the bytes of this file unchanged` |
| Change bar | `"{name}" changed on disk. Your changes are not saved.` with `Compare`, `Reload`, `Keep my changes` |
| Reloaded (announce only) | `"{name}" changed on disk. The editor shows the new text.` |
| Deleted bar | `"{name}" is no longer on the disk.` with `Save again`, `Close` |
| Moved bar | `"{name}" was renamed or moved to "{path}".` with `Use the new path`, `Keep the old path` |
| Gone sheet (save) | `"{name}" is no longer on the disk.` with `Save again`, `Cancel` |
| Encoding sheet | `"{name}" has characters that {encoding} cannot store. The first one is on line {line}.` with `Save as UTF-8`, `Cancel` |
| Reopen refused (toast) | `Save or close the changes first.` |
| Compare tab | `Compare: {name}` |
| Compare, no difference | `The file on disk and the editor have the same text.` |
| Compare, too different | `The texts are too different to compare here.` |
| Large file notice (pane) | `"{name}" is {size}. It opens read-only in the editor.` with `Open in editor` |
| Large, size | `Read-only: the file is larger than 16 MB.` |
| Large, long line | `Read-only: the file has a line longer than 32 KB.` |
| Large, scan | `Reading lines: {percent} %` |
| Large, find | `Not found after line {line}.` |
| Picker wait | `Reading the symbols…` |
| Picker timeout (toast) | `The symbols are not ready. Try again.` |
| Replace, not valid | `The replacement is not valid: {reason}. Nothing was replaced.` |
| Replace, slow | `The pattern is too slow. Nothing was replaced.` |
| Replace, too many | `There are more than 100,000 matches. Nothing was replaced.` |
| Folder result rows | `Failed: the replacement is not valid`, `Failed: the pattern is too slow` |
| Review sheet error | `The replacement is not valid: {reason}` |

Remove the strings `Read-only: this file is not UTF-8.`, `Read-only: this file has mixed line endings.` and
`"{name}" has a very long line. It opens in the hex view.` from use (mark them "replaced" in the note).

## 3. Steps

### Step 1 (hard): the core: encodings, line endings, diff, save, failure tests

Files: `src/plat/plat_text.h`, `src/plat/win/text.c`, `src/plat/plat_base.h` (one error value),
`src/ed/edfile.h`, `src/ed/edfile.c`, new
`src/ed/edtext.c`, new `src/ed/eddiff.h`, new `src/ed/eddiff.c`, `src/ed/edsearch.c` (only if it calls
`edfile_save_lines` or reads `ED_RO_EOL`; check with Grep), `cmake/editor.cmake`, `CMakeLists.txt` (test names
only), `tests/test_edfile.c`, new `tests/test_eddiff.c`, new `tests/test_edfixture.c`, `src/ui_coder.c` (only the
call of the new save function, so that the build stays green; no UI change).

1. Add the three code page functions (section 2.2) to `plat_text.h` and `win/text.c`. Pass `NULL` for the
   used-default flag when cp is 65001.
2. Add `ED_ENC_ANSI`, `code_page`, `new_eol`, `EdEolMap`, `ED_KIND_LARGE_LINE`, `ED_SAVE_GONE`,
   `ED_SAVE_ENCODING`, `EdSaveArgs`, `edfile_save_text`, `EdFault` and `edfile_test_fault` to `edfile.h`. Keep
   `ED_RO_EOL` as a value, but nothing sets it now. Update the comment at the top of `edfile.h`.
3. Write `edtext.c`: `ed_decode_line`, `ed_encode_line`, the split at LF, CRLF and CR, and the lossless check.
4. Change `edfile_classify` to the rules of section 2.2 and 2.3. It gets the code page as a new argument (the
   loader passes `plat_ansi_code_page()`; tests pass fixed values).
5. Change `load_file`: decode to UTF-8, join the lines with "\n", and make the map for a mixed file. Add
   `edload_request_as` with a forced encoding.
6. Write `eddiff.c` (section 2.4).
7. Change `save_with` and the producer (section 2.5). Remove `edfile_save_lines`. Change its caller in
   `ui_coder.c` to `edfile_save_text` with `map` NULL and keep the present behaviour there.
8. Tests in `tests/test_edfile.c` (keep the present tests and change only what the new rules change):
   - Each encoding and each line-ending style: load, then save with no edit, gives the same bytes. Include UTF-16
     BE and LE with and without BOM, ANSI with code page 1252, CR only, mixed, no final line break, empty file.
   - Mixed file: change the text of line 2, insert a line after line 3, delete line 5, then undo-like restore of
     the original lines: the endings of the unchanged lines stay; the restored text gives the original bytes.
   - ANSI with a character that 1252 cannot store: `ED_SAVE_ENCODING`, the right line and column, the file does
     not change, no temporary file stays.
   - UTF-16 with a lone surrogate and ANSI bytes that do not round trip: `ED_RO_ENCODING`.
   - Each failure way of the save. For each one, check that the original bytes are the same (compare all
     bytes), that the folder has no new file (except the kept temporary file where the result says so), and that
     the `EdText` did not change:
     1. Target deleted after the load: `ED_SAVE_GONE`, no file is made. With `force`: the file is made with the
        text.
     2. Read-only attribute set after the load: `ED_SAVE_READ_ONLY`; the attribute stays.
     3. Folder denied: deny "create files" (FILE_ADD_FILE) on the fixture folder for the current user. Use
        `SetNamedSecurityInfoW` in the test (tests may include `windows.h`) or `icacls.exe` through
        `plat_proc_start`. Result `ED_SAVE_FAILED` with `PLAT_ERR_ACCESS_DENIED`. Remove the deny entry
        before the cleanup, also when the test fails.
     4. Disk full: `ED_FAULT_WRITE` after 100 KB of a 1 MB text: `ED_SAVE_FAILED`, `PLAT_ERR_DISK_FULL`.
     5. Flush failure: `ED_FAULT_FLUSH`.
     6. Changed on disk since the load (another write with a new size, then one with the same size and a new
        written time, then a delete and a new file with the same name): `ED_SAVE_CHANGED` each time; the bytes on
        disk are those of the other writer. With `force`: the editor's bytes.
     7. Replace refused: `ED_FAULT_REPLACE`: `ED_SAVE_FAILED`, the temporary file is gone.
     8. Replace removed the target: `ED_FAULT_REPLACE_GONE`: the result is `ED_SAVE_OK` (the temporary file got
        the name) or `ED_SAVE_KEPT` (the temporary file holds the text). Check the bytes of the file that holds
        the text.
     9. Another program holds the target open without delete sharing: the save fails, the original stays.
     10. Crash during the save: the test starts itself again (`test_edfile --child-save <path> <seed>`) with
         `plat_exe_path` and `plat_proc_start`. The child saves two different 8 MB texts in turn, without end.
         The parent kills it with `plat_proc_kill` after a random time (20 runs, 5 to 300 ms). After each kill,
         the file holds all bytes of text A or all bytes of text B, never a mix. Delete the left temporary files
         in the fixture folder after the check.
   - The save keeps the hidden attribute, the creation time and the `Zone.Identifier` stream (`plat_zone_id`
     before and after).
   - A save through a symbolic link writes the target and keeps the link. Skip this check when the test cannot
     make a link (no developer mode); print that it skipped.
9. `tests/test_eddiff.c`: empty sides, the same sides, one insert, one delete, a block move, repeated lines, and a
   random test (seeded) that checks that the ops cover both sides. A timing check: 500,000 lines with 1,000
   scattered edits; print the time.
10. `tests/test_edfixture.c`: make `%TEMP%\conq-edfixture-<pid>` with `powershell -NoProfile -ExecutionPolicy
    Bypass -File <source>\tools\make_text_fixture.ps1 -Path <folder> -LargeMB 17` (the source folder comes from
    a compile definition set in `cmake/editor.cmake`). Read `expected.json` with a small reader in the test (the
    file is an array of flat objects). For each file: copy it to a work folder, load it with `edload_read`, check
    the encoding, BOM and line endings against the JSON (`windows-1252` is ANSI when the code page is 1252; on
    another code page expect `ED_RO_ENCODING`; `ascii` is UTF-8), then save it with no edit and compare all
    bytes with the original. Files with `hex_view` true must classify as hex. `large\large.log` must be
    `ED_KIND_TOO_LARGE`, and `misc\long-line.txt` `ED_KIND_LARGE_LINE`. The read-only file must give
    `ED_RO_ATTR`. Delete the folder at the end (`plat_delete_tree_quiet`). Set a ctest timeout of 300 seconds.
11. Add `edtext.c` and `eddiff.c` to `conq_editor`, and `eddiff edfixture` to `conq_editor_tests` in
    `cmake/editor.cmake`. Add the two names to the `foreach` list in `CMakeLists.txt` with one small edit.

Checks: the Release build has no warnings; `check_plat` passes; ctest passes, with `edfile`, `eddiff` and
`edfixture` green. Run `test_edfile` three times in a row (the crash test is random). Write the measured diff time
and the crash runs in the step report.

### Step 2 (normal): the editor UI for encodings and line endings

Files: `src/ui_coder.c`, `src/ui_commands.c`, `src/ui_commands.h`, `docs/notes/m10-wording.md`,
`docs/notes/commands.md`.

1. `EdDoc` keeps the map (free it in `doc_free` and `reload`) and `format_changed`. `adopt` takes the map from
   the load. `modified` includes `format_changed`.
2. `save_doc` calls `edfile_save_text` with the map. Handle `ED_SAVE_GONE` (sheet variant, `Save again` saves
   with force) and `ED_SAVE_ENCODING` (the encoding sheet; `Save as UTF-8` sets UTF-8 without BOM and saves;
   Cancel moves the caret with `bare_doc_select`). After every failed result the document stays modified.
3. Change `read_only_reason` and `save_reason_ro` to the new strings.
4. Status line: the encoding and line-ending buttons with their menus (section 2.8).
5. Add the rows `coder encoding`, `coder reopen` and `coder eol` of section 2.8 to `src/ui_commands.c` and
   their ids to `src/ui_commands.h`. Add their cases to the present `coder` switch. Step 3 adds `coder reload`
   and `coder compare`.
6. Add the wording of section 2.10 to `docs/notes/m10-wording.md` and the commands to `docs/notes/commands.md`.

Checks: build and ctest green. With a copy of the fixture under `%TEMP%` and `CONQUEROR_STATE_DIR` set: open each
encoding and line-ending file, type one character, remove it, save, and compare the bytes with the original
(`fc /b`). Change the encoding of a UTF-8 file to UTF-16 LE, save, reopen: the status line shows UTF-16 LE. Type a
CJK character in the ANSI file and save: the encoding sheet shows and the file does not change. Close the
document with a changed encoding only: the close sheet asks. A Bare capture of the status line menus in Normal
light and Liquid dark.

### Step 3 (hard): external-change detection, reload and compare

Files: new `src/ed/edwatch.h`, new `src/ed/edwatch.c`, `src/plat/plat_file.h`, `src/plat/win/file.c`,
`src/ui_coder.c`, `src/ui_commands.c`, `src/ui_commands.h`, `docs/notes/commands.md`, `cmake/editor.cmake`, new
`tests/test_edwatch.c`, `CMakeLists.txt` (test name only).

1. Add `plat_path_from_id` (section 2.6).
2. Write `EdWatch` (section 2.6). The control event wakes the thread after `edwatch_set` and
   `edwatch_check_all`. `edwatch_stop` sets the stop event and joins the thread.
3. In `ui_coder.c`: start the watch with the loader, set a key for each document with a path, remove it in
   `doc_free`, and change it on `Use the new path`. Take the events in each frame. Add `check_ticket`, the bars,
   Reload (one undo step), Keep my changes, Compare documents (spans for `+` and `-` lines), the deleted and
   moved bars, and the rate limit of the automatic reload. Add the rows `coder reload` and `coder compare`
   (section 2.8) and their cases.
4. Window activation: `edwatch_check_all` (see section 2.6 for the fallback).
5. `tests/test_edwatch.c`: in a `%TEMP%` folder: a write (event with the new size), a write with the same size
   (event with the new time), a delete (exists false), a rename in the folder (`moved_to` is the new path), a
   move to a subfolder (`moved_to` through `plat_path_from_id`), a delete to the Recycle Bin is not needed (no
   shell in tests). Each event comes within 2 seconds. No event comes for a file of the folder that is not a key.
   Stop with keys set ends the thread within 1 second.

Checks: build and ctest green. Manual, with a copy of the fixture and `CONQUEROR_STATE_DIR` set (use PowerShell
to change the files while Conqueror runs):
- A document without changes reloads when PowerShell writes the file, and the caret line stays.
- A document with changes shows the bar. Compare shows the right `-` and `+` lines. Reload shows the disk text,
  and Ctrl+Z gives back the typed text. Keep my changes, then Save, writes without the sheet.
- The editor's own save does not show the bar (save ten times quickly).
- Delete the file: the deleted bar shows; Save again makes the file. Rename the file in the same folder and move
  it to a subfolder: the moved bar shows the new path, and `Use the new path` saves to the new path.
- One recording (real input) of the bar, Compare and Reload. Captures of the bar in Normal light and Liquid dark.

### Step 4 (hard): the large-file mode

Files: new `src/ed/edbig.h`, new `src/ed/edbig.c`, new `src/ui_bigtext.c`, `src/ui_coder.c`, `src/app.h`
(declarations only), `cmake/editor.cmake` (the `edbig.c` source), `CMakeLists.txt` (the `ui_bigtext.c` source
next to `ui_hex.c`, and the test name), new `tests/test_edbig.c`, `docs/notes/m10-wording.md` (if step 2 did
not add the large-file strings).

1. Write `EdBig` (section 2.7): the worker, the sparse index, the block requests with priority, the cache, find,
   cancel and stop.
2. Write `ui_bigtext.c` in the style of `ui_hex.c`: virtual rows, the line numbers, Go to line, find, the status
   line, `Show in hex view`, Ctrl+C. Rows of blocks that are not read yet show "…" and the wake redraws them.
3. `ui_coder.c`: `ED_KIND_TOO_LARGE` and `ED_KIND_LARGE_LINE` open the large view in the workspace, and the
   preview pane shows the notice of section 2.10. The watch of step 3 shows the change bar with `Reload` for a
   large view.
4. `tests/test_edbig.c`: a generated 40 MB file with mixed endings (LF, CRLF, CR) and known line numbers: line
   counts, the text of lines near each index point, the last line without an ending, UTF-16 LE text, a 1 MB line
   (cut at 4,096 bytes, full length right), find forward and its line, and cancel during the scan (stop within
   200 ms).

Checks: build and ctest green. Make the fixture with the 500 MB file (`-LargeMB 500`). Open `large\large.log`:
measure the time to the first rows and the frame times during the scan (build median, p95, worst) on the real
clock, and write them in the step report. Scroll to the end with the scroll bar while the scan runs; go to line
5,000,000; find `5000000 INFO`; close the view during the scan (the worker stops, no handle stays: rename the
file in PowerShell). Open `misc\long-line.txt`: the large view, not the hex view. A recording with real input
and captures in Normal light and Liquid dark.

### Step 5 (hard): the review leftovers (a) to (d)

Files: `..\Bare\include\bare.h`, `..\Bare\src\core\doc.c`, `..\Bare\src\core\doc_view.c` (only if the error
display needs it), a Bare test file if Bare has tests for the find bar (check with Grep), `src/ui_coder.c`,
`src/ui_coder_find.c`, `src/ed/edsearch.h`, `src/ed/edsearch.c`, `tests/test_edsearch.c`.

1. (a) The picker of section 2.9 (a).
2. (b), (d) The Bare change of section 2.9: `BARE_FIND_REPLACING`, `BareFinder.failed`, all or nothing in
   `bare__doc_replace_all`, the messages and the announcement. `BareFinder` initializers that do not name
   `failed` stay valid (it is the last member). Then `f_prepare`, `f_replace`, `f_failed` and `edregex_error` in
   Conqueror.
3. (c), (d) `EdOpenSet`, its use in `run_job` and in each frame while a job runs, the two checks in the worker,
   and the whole-file failure of `replace_bytes`. The review sheet check of the replacement.
4. Tests in `tests/test_edsearch.c`: a replacement `$5` with one group: the folder replace fails the file and
   the bytes stay; a pattern that reaches the match limit in the second half of a file: the file fails and the
   bytes stay; an open set with 100 entries (more than `ED_DOCS_MAX + 2`) skips all those files; a file that
   joins the set after the job started (put it in the set from the test before the worker reaches the file;
   use a wake or a pause hook) is skipped; a path with another spelling (short name or other case) of a file in
   the set is skipped through the identity. If Bare has find-bar tests, add: replace all with `$5` replaces
   nothing and sets the error; replace all over the time limit replaces nothing.

Checks: build and ctest green, and the Bare build green (Conqueror's build builds Bare). Manual in the editor
with `CONQUEROR_STATE_DIR` set: a 2 MB C file opens the symbol picker at once and the frames stay below 16 ms
while it reads the symbols; regex replace all with `$5` shows the error and changes nothing (Ctrl+Z has nothing
to undo); a slow pattern on a 10 MB text shows the slow message and changes nothing; a folder replace with 40
documents open with changes skips each of them (result rows `Skipped: open with changes`).

### Step 6 (normal): documents, final pass and hand-off

Files: `docs/notes/code-editor.md`, `README.md` (the editor section and the test list), the work log,
the task list (only the box of this task).

1. Update `docs/notes/code-editor.md`: the encodings, the line-ending map, the save rules and failure results,
   the watch, the large-file mode, and the leftovers that this task fixed.
2. Update the README editor section and its list of tests.
3. Run the full check list of the project rules for this task: Release build, ctest, captures and a short recording of
   the status line menus, the change bar, Compare and the large view, live frame times of the large view.
4. Write one work log entry (what changed, what was checked, the measured times, what is open). Mark the task
   `[x]` in the task list only when steps 1 to 5 are done and their checks passed; else leave `[~]` and list the open
   parts.

Checks: the documents use STE and the wording of section 2.10; build and ctest green one more time.

## 4. Risks

- **Data loss.** The rules of section 2.1 are the guard: the save writes the document text only, never into the
  original, and only after a lossless proof at load. The fault tests and the crash test of step 1 cover each
  failure way. `ReplaceFileW` keeps the target's ACL, attributes and streams, but it breaks hard links: files with
  more than one link stay read-only. A crash can leave a temporary file with the user's text; the editor keeps
  it and does not delete it.
- **A wrong map entry** (a hash collision, the positional fallback in a very large changed block) can only change
  the line ending of a line in a mixed file. It cannot change text. Write this limit in `docs/notes/code-editor.md`.
- **ANSI depends on the machine.** A file that round trips on code page 1252 can be read-only on code page 932.
  The tests branch on `plat_ansi_code_page()`.
- **UTF-16 without BOM** detection can be wrong for binary data with many zero bytes. The lossless check and the
  U+0000 rule send such data to the hex view. `coder reopen` corrects a wrong choice.
- **Threading.** `EdWatch`, the loader, the `EdBig` workers and the replace job share no data with the UI except
  through their locks. The UI never waits on a worker in a frame. `edwatch_stop`, `edbig` close and
  `edload_stop` join their threads at quit; a slow network stat can delay the quit: use
  `plat_file_cancel_io` where a handle exists, and keep stats out of locks.
- **Own events.** The editor's own save makes watch events. The hash check of the check load stops a false bar.
- **The folder replace race.** A document that gets its first change between the last check and the write
  sees the change bar; its save asks. No text is lost.
- **Bare change.** `BareFinder.failed` is a new last member, so old initializers stay valid. The all-or-nothing
  rule changes the behaviour of Replace all for every Bare app: write it in the Bare header comment.
- **Large files on slow drives.** The large view reads blocks on its worker only. The save of a 16 MB document
  stays on the UI thread (as now); on a slow network share it can take more than one frame. This task does not
  move the save to a thread; write it as open in the work log if the measured time on a local disk is above 100 ms.
- **Security.** File names in bars and sheets are text, not commands. `plat_path_from_id` opens with attribute
  access only. The test that changes an ACL works only on its own `%TEMP%` folder and removes the deny entry.
- **Parallel work.** m11-lua-scripts edits `CMakeLists.txt`, `src/ui_commands.c`, the work log and the task list.
  Keep editor sources and tests in `cmake/editor.cmake`. Re-read before each edit of a shared file.

## 5. Not in this task

Save as and new files; remote and peer files; editing of files with more than one hard link; a recovery file
for unsaved text; a save on a worker thread; UTF-32; a choice of code page other than the system code page;
an undo for the folder replace.

## 6. Needs the owner at the machine

- A Narrator run over the status line menus, the change bar, the Compare document, the large view and the new
  sheets.
- A save on a network share and on a FAT32 or exFAT USB drive (the `plat_move` fallback of the replace).
- A run with another system code page (for example 932), which needs a change of the system locale and a restart.
- A save of a file in a OneDrive folder (online-only and pinned files).
