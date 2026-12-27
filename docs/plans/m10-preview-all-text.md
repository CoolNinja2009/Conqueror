# Plan: the editor preview for all text files (milestone 10 follow-up)

The task list item: "Editor preview for all text files" (owner request, 2026-12-17).

## 1. The problem

The preview pane (`ui_preview` in `src/ui_panels.c`) asks `ui_coder_preview_wants` (`src/ui_coder.c`) if the
editor draws the pane. Today the decision uses only the name:

- `text_ext()` in `src/ui_panels.c` is a list of 45 extensions. A file with one of these extensions shows the editor
  frame at once. Its load starts 120 ms (`PREVIEW_DELAY`) after the focus stops.
- `binary_ext()` in `src/ui_coder.c` is a list of 70 extensions. These files always show the classic preview, also
  when they are text (for example `.obj` models, `.dat` and `.bin` files that are text).
- All other files are "unknown" (`P.unknown`). A name without an extension (`LICENSE`, `Makefile`), a dot file
  (`.gitignore`: `fs.c` gives no extension to a name that starts with a dot) and an extension such as `.vue`,
  `.php` or `.sln` are unknown. An unknown file shows the classic preview with the large shell icon during the
  120 ms delay and during the load. When the load says "text", the pane changes to the editor. This is the
  large-icon flash.
- An unknown file larger than `ED_TEXT_MAX` (16 MB) never shows the editor. A known text file larger than 16 MB,
  or with a line longer than 32 KB, shows a notice ("... It opens read-only in the editor.") and not the text.
- An entry in an archive shows the classic preview while `ui_arc_preview_path` extracts its copy. Entries larger
  than 16 MB get no copy.
- When the coder declines a file with a `text_ext()` extension, `ui_panels.c` reads 6 KB on the UI thread
  (`read_text`) and shows it under the icon. After this change, this path has no text file to show.

## 2. The design

### 2.1 Three name classes, then a content sniff

`ui_coder.c` gets one function `name_class(const FsEntry *e)` that replaces `text_ext()` (ui_panels.c) and the
`text_type` argument. It gives:

- `NAME_TEXT` (probably text): the old `text_ext()` list, every extension that `edlang_for(name, NULL)` knows, a
  short list of more text extensions (`vue svelte php rb swift gradle props targets vcxproj sln srt vtt tex diff
  patch rst adoc conf properties env`), and a short list of whole names (case-insensitive: `LICENSE`, `COPYING`,
  `README`, `CHANGELOG`, `AUTHORS`, `NOTICE`, `CODEOWNERS`, `Makefile`, `GNUmakefile`, `Dockerfile`,
  `Containerfile`, `Vagrantfile`, `Gemfile`, `Rakefile`, `Procfile`, and dot files that start with `.git`,
  `.editorconfig`, `.env`, `.npmrc`, `.clang-format`).
- `NAME_BINARY` (always binary): `binary_ext()` without `obj`, `dat` and `bin`. These three are often text, so the
  sniff decides them.
- `NAME_UNKNOWN`: all other files.

The name class is only the first guess. It never makes the final decision for a file that the sniff can read. The
final decision is the content: a sniff of the first bytes with the same classify code as the editor. This keeps the
decision data-driven. The name lists only decide what the pane shows during the few milliseconds of the sniff.

### 2.2 The sniff (src/ed/edfile.c)

- New pure function `edfile_sniff(const uint8_t *b, size_t n, uint64_t file_size, uint32_t cp, EdFileInfo *info)`.
  It classifies a sample of the first bytes with `classify()`. It sets `info->disk.size` to `n` for the classify
  (so a file larger than 16 MB does not give `ED_KIND_TOO_LARGE`), then sets it back to `file_size`. When the
  sample is shorter than the file and the result is ANSI or `ED_ENC_UNKNOWN`, it tries again without a UTF-8
  character that the sample end cut. This is the code that `edbig.c` has now (lines 735 to 751); move it into
  `edfile_sniff` and call `edfile_sniff` from `edbig.c`, so the two use the same rule.
- New `#define ED_SNIFF_BYTES (16u * 1024u)`.
- New load flags: `ED_LOAD_SNIFF = 2` (read at most `ED_SNIFF_BYTES`, call `edfile_sniff`, give no text) and
  `ED_LOAD_FIRST = 4` (put the request at the head of the queue, not the tail). `load_file` keeps its online-only
  check before the open: a sniff of an online-only file never opens it, so it never starts a download.
- A sniff result is an `EdLoad` with `info.kind` `ED_KIND_TEXT`, `ED_KIND_HEX`, `ED_KIND_ONLINE_ONLY` or
  `ED_KIND_ERROR`, `info.disk.size` the size of the file, and `text == NULL`. A sniff never gives
  `ED_KIND_TOO_LARGE` or `ED_KIND_LARGE_LINE`.
- The sniff adds no rule of its own (no count of control bytes). A file that the sniff calls text is a file that
  the Editor tab opens as text.

### 2.3 The preview state (src/ui_coder.c)

New fields in `P`: `int cls` (the name class), `int verdict` (`V_PENDING`, `V_TEXT`, `V_BINARY`), `uint64_t key`,
`uint64_t sniff` (the ticket), `double sniff_since`, `int mode` (what `ui_coder_preview_draw` draws: `PM_BLANK`,
`PM_EDITOR`). `P.unknown` goes away.

The sniff cache: a ring of 128 entries `{ uint64_t key; uint8_t verdict; }`. The key is `ed_hash` of the path
(the bytes of the wide string), then the size and the written time of the `FsEntry`. A changed file has a new
key. For an archive entry, the key uses the copy path.

On a change of the focus file (`ui_coder_preview_wants`):

1. `preview_leave()` as now (a document with changes goes to the workspace; it is never dropped).
2. A folder, `NAME_BINARY`, or no `show`: the classic preview. No sniff, no load, no editor flash.
3. The cache has the key: the verdict is known at once.
4. Else, with a loader: start a sniff with `ED_LOAD_SNIFF | ED_LOAD_FIRST` (and `ED_LOAD_COPY` for a copy).
   Without a loader: `NAME_TEXT` is `V_TEXT`, `NAME_UNKNOWN` is `V_BINARY` (the old behaviour).

What the pane shows in each frame:

| Verdict | `NAME_TEXT` | `NAME_UNKNOWN` |
|---|---|---|
| `V_PENDING`, less than 150 ms | the empty editor frame | the blank pane (the pane surface, no icon, no text) |
| `V_PENDING`, 150 ms or more (a slow disk) | the empty editor frame | the classic preview |
| `V_TEXT` | the editor frame, then the editor | the editor frame, then the editor |
| `V_BINARY` | the classic preview | the classic preview |

`V_TEXT` comes from `ED_KIND_TEXT`. `V_BINARY` comes from `ED_KIND_HEX`. `ED_KIND_ONLINE_ONLY` and `ED_KIND_ERROR`
give `V_TEXT` for `NAME_TEXT` (the editor shows its notice, as now) and `V_BINARY` for `NAME_UNKNOWN`. Only
`ED_KIND_TEXT` and `ED_KIND_HEX` go into the cache.

The 120 ms delay stays. It starts at the focus change, not at the sniff result. The document load
(`doc_new`) starts only when the verdict is `V_TEXT` and the delay is over. The sniff does not wait for the delay:
it reads only 16 KB.

After the load:

- `ED_KIND_TEXT`: the editor, as now.
- `ED_KIND_HEX` (a zero byte after the first 16 KB): free the preview document, set `P.dropped`, show the
  classic preview. This is the only editor-to-classic change, and it is rare.
- `ED_KIND_TOO_LARGE` or `ED_KIND_LARGE_LINE`: the preview opens the large-file view (section 2.4) in
  `ui_coder_preview_wants`, not in `body()`. When its sample is ready and `ui_big_binary()` is true, drop to the
  classic preview as for `ED_KIND_HEX`.
- `ED_KIND_ONLINE_ONLY`, `ED_KIND_ERROR`: the notice, as now.

### 2.4 The large-file view in the preview pane

- `src/ui_bigtext.c`: new `void ui_big_draw_preview(UiBig *v)`. It draws the list of lines and the scroll bar only:
  no tools row (Go to line, Find) and no note. It uses the same rows, the same `edbig_want` and the same wheel
  code as `ui_big_draw`. Put the shared part in a static function. The list in the preview pane does not take the
  keyboard focus by itself (the file list keeps the arrow keys).
- `src/app.h`: the prototype, next to the other `ui_big_*` lines.
- `src/ui_coder.c`: `body(d, true)` draws `ui_big_draw_preview(d->big)` for a large file. Above it,
  `ui_coder_preview_draw` shows the read-only line from section 2.6. "Open in editor" moves the document with its
  `UiBig` into the workspace. The workspace then draws the same `UiBig` with `ui_big_draw` (no second worker).
- The worker of the view indexes the whole file while the file has the focus. `ui_big_free` cancels the worker
  and joins its thread when the focus moves. The worker checks the cancel flag between 1 MB reads, so the join
  waits for one 1 MB read at most. Step 4 measures this.

### 2.5 Archives

- `src/ui_arc.c`: new `bool ui_arc_preview_busy(Tab *t, const FsEntry *e)`. It is true while the preview copy of
  this entry is extracted (the `PV` job of this entry is in work). Prototype in `src/app.h` next to
  `ui_arc_preview_path`.
- `ui_preview` passes it to `ui_coder_preview_wants` in place of `text_type`. New signature:
  `bool ui_coder_preview_wants(Tab *t, const FsEntry *e, bool show, const wchar_t *copy, bool copy_busy)`.
- While the copy is busy, the path is not known yet: `NAME_TEXT` shows the empty editor frame and `NAME_UNKNOWN`
  shows the blank pane (the 150 ms rule of the table applies, from the focus change). When the copy is there, the
  sniff runs on the copy as for a file on the disk.
- An entry larger than 16 MB gets no copy (`ui_arc_preview_path`). It keeps the classic preview. This is a known
  limit: a preview must not extract a large entry. "Open" still opens it.
- No prefetch in an archive.

### 2.6 What the pane draws (src/ui_coder.c, src/ui_panels.c)

- `PM_EDITOR` without a loaded document: the header row (name, Save, Open in editor), the size and time line, and
  an empty editor surface (the colour, radius and border of the editor area in `draw_editor`, from `surface()`).
  `Opening "{name}"` shows on the surface only when the load takes more than 300 ms (a `bare_wake_in` for that
  time), so a fast load shows no text flash.
- `PM_BLANK`: the pane surface only. No icon, no name, no text. It lasts one or two frames on a local disk.
- A large file: under the size and time line, the line `Large file: read-only.` Add it to
  `docs/notes/m10-wording.md` (a new row next to "Large file notice (pane)", which the preview no longer uses for
  a text file; keep the row for the error case where the view cannot start).
- `src/ui_panels.c`: remove `text_ext()`, `read_text()`, the static `text` and `text_for`, and the text box under
  the metadata. After this change, no text file reaches the classic preview, so this code only read binary files
  on the UI thread. The classic layout (picture or large icon, name, Type, Size, Modified, Location) stays.

### 2.7 Prefetch for arrow keys

When the verdict of the focus file is known, `ui_coder_preview_wants` starts a sniff (tail of the queue, no
`ED_LOAD_FIRST`) for the entry before and the entry after the focus entry in the tab's list (`tab_find`,
`tab_at`). Only for files that are not `NAME_BINARY`, not in the cache, not in an archive. At most two prefetch
tickets are in work. On a focus change, cancel each prefetch ticket whose key is not the new focus file or one of
its two neighbours; a ticket for the new focus file becomes the focus sniff. Results go into the cache. With this,
an arrow-key move usually finds the verdict in the cache, and the blank pane does not show.

### 2.8 The preview log (for the checks)

`CONQUEROR_PREVIEW_LOG=<file>`: `ui_coder.c` writes one line each time the pane state changes: the time in ms
from the start, the file name, the name class, and the state (`classic`, `blank`, `frame`, `opening`, `editor`,
`big`, `notice`). Use `fopen` with the UTF-8 path from `getenv`, as `main.c` does for `CONQUEROR_FRAMETIMES`. It
writes nothing when the variable is not set. Document it in README.md next to `CONQUEROR_DND_LOG`.

## 3. Risks

- **Data loss.** A preview document with changes must never be freed. Every path change, also a change to the
  classic or blank state and every drop after `ED_KIND_HEX` or a binary large file, goes through
  `preview_leave()`. A document with `ED_KIND_HEX` or a large file has no `BareDoc`, so it cannot have changes. The
  preview never writes a file. The sniff opens files read-only with `PLAT_SHARE_ALL`.
- **Threading.** The sniff uses the existing loader thread and its queue, lock and cancel. Each ticket that the
  preview starts is either taken (`edload_take` then `edload_free`) or cancelled (`edload_cancel`); keep the
  tickets in `P` and cancel them all in `preview_leave` when the path changes and in `ui_coder_quit` before `edload_stop`. The
  `ED_LOAD_FIRST` head insert changes the queue under the same lock. The large-file view in the preview adds one
  worker for each large text file with the focus; `ui_big_free` joins it on the UI thread.
- **Frame times.** No file read happens on the UI thread after this change (`read_text` goes away). The join of
  the large-file worker is the one blocking call: step 4 measures it on a 40 MB file. If a focus move away from a
  large file costs more than 8 ms, report it in the work log and the task; do not change `edbig.c` threading in this
  task.
- **Online-only and network files.** The sniff and the prefetch never open an online-only file (the loader checks
  the attributes before the open). The prefetch reads at most 2 x 16 KB more for each focus move. On a slow share
  the 150 ms rule shows the classic preview, so the pane never waits for the disk.
- **Security.** The sniff reads bytes and classifies them. It runs no code and calls no shell handler. The preview
  log writes only file names to a file that the user names.
- **Other sessions.** `src/app.h` and the task list, the work log change in other sessions now. Read them again just
  before each edit and make small exact edits.

## 4. Steps

### Step 1 (normal): the fixture, the preview log, and the reproduction

Files: `tools/make_preview_fixture.ps1` (new), `src/ui_coder.c` (the log only), `README.md` (one line),
this plan (section 5).

1. Write `tools/make_preview_fixture.ps1 [-Path <folder>]` (default `%TEMP%\Conqueror-preview-fixture`). It calls
   `tools\make_text_fixture.ps1 -Path <Path>\text -LargeMB 40`, then adds, in `<Path>`: `LICENSE`, `Makefile`,
   `Dockerfile`, `.gitignore`, `.editorconfig`, `.env`, `app.vue`, `app.svelte`, `index.php`, `tool.rb`,
   `main.swift`, `build.gradle`, `dir.props`, `proj.vcxproj`, `all.sln`, `film.srt`, `paper.tex`, `fix.diff`,
   `fix.patch`, `model.obj` (text), `table.dat` (text), `blob.bin` (binary), `blob` (binary, no extension),
   `fake.txt` (binary), `notes.unknownext` (text), `min.js` (one line of 100 KB), `big.log` (40 MB of text),
   `pic.png` (made with System.Drawing), `tool.exe` (a copy of `%WINDIR%\System32\where.exe`), `pack.zip`
   (`Compress-Archive` of five of the text files above plus `blob`), and an empty folder. It writes
   `expected.json`: for each name, `editor` or `classic`.
2. Add the preview log (section 2.8) to the current code, with no other change.
3. Build `build-m10-preview`. Run Conqueror on the fixture with `CONQUEROR_STATE_DIR` set to a temporary folder,
   `CONQUEROR_PREVIEW_LOG` set, and a `BARE_EVENTS` script that presses Down through all entries with a pause of
   400 ms, then again with a pause of 40 ms (fast moves), then opens `pack.zip` and moves through it.
4. Write the list into section 5 of this plan: each text file that shows the large icon, and when (during the
   delay, during the load, after the load, never the editor).

Checks: the Conqueror target builds; `ctest` passes; the log has one block of lines for each fixture entry; the
list in section 5 agrees with a `BARE_CAPTURE` of three of the files.

### Step 2 (hard): the sniff in the editor core

Files: `src/ed/edfile.h`, `src/ed/edfile.c`, `src/ed/edbig.c`, `tests/test_edfile.c`.

1. Add `ED_SNIFF_BYTES`, `ED_LOAD_SNIFF`, `ED_LOAD_FIRST` and `edfile_sniff` (section 2.2), with a comment in the
   header that says what the sniff gives and that it never opens an online-only file.
2. In `load_file`, for `ED_LOAD_SNIFF`: after the online-only check and the open, read at most `ED_SNIFF_BYTES`
   (also for a file larger than `ED_TEXT_MAX`), call `edfile_sniff`, keep `info.disk` from `plat_file_info`, give
   no text. Check the cancel flag as now.
3. In `edload_request_as`, put a request with `ED_LOAD_FIRST` at the head of the queue.
4. In `edbig.c`, replace the sample code (lines 735 to 751) with a call to `edfile_sniff`. Keep its result the same.
5. Tests in `tests/test_edfile.c`: `edfile_sniff` on UTF-8 cut in a character at the sample end (text), a zero
   byte (hex), UTF-16 LE without a BOM (text), an empty sample (text), Windows-1252 bytes (text, ANSI), a sample of
   a file of `ED_TEXT_MAX + 1` bytes (text, not too large). A loader test: `ED_LOAD_SNIFF` on a 20 MB text file
   and on a file with a zero byte at byte 100 gives `ED_KIND_TEXT` and `ED_KIND_HEX`, `text == NULL`, and the full
   size in `info.disk.size`. A queue test: with a large load in work, a normal request and then an
   `ED_LOAD_FIRST` request; the `ED_LOAD_FIRST` result comes first.

Checks: `test_edfile`, `test_edbig` and all other tests pass; the Conqueror target builds; no Windows header in
`src/ed/` (`check_plat`).

### Step 3 (hard): the preview state, the large-file view in the pane, archives and the panel cleanup

Files: `src/ui_coder.c`, `src/ui_bigtext.c`, `src/ui_panels.c`, `src/ui_arc.c`, `src/app.h`,
`docs/notes/m10-wording.md`.

1. `ui_coder.c`: `name_class`, the sniff cache, the new `P` fields, the new `ui_coder_preview_wants` (sections 2.1,
   2.3, 2.5, 2.7), the cancel of all preview tickets in `preview_leave` and at shutdown, and the drop to the
   classic preview after `ED_KIND_HEX` or a binary large file. Update the file comment at the top ("The preview
   pane: ...", "Large files ...").
2. `ui_coder.c`: `ui_coder_preview_draw` draws `PM_BLANK`, the empty editor surface, the 300 ms `Opening` rule and
   the large-file line (section 2.6). `body(d, true)` draws `ui_big_draw_preview`.
3. `ui_bigtext.c` and `app.h`: `ui_big_draw_preview` (section 2.4).
4. `ui_arc.c` and `app.h`: `ui_arc_preview_busy` (section 2.5).
5. `ui_panels.c`: the new call, and the removal of `text_ext`, `read_text` and the text box (section 2.6).
6. `app.h`: the new signature of `ui_coder_preview_wants`.
7. `docs/notes/m10-wording.md`: the new row.

Checks: the Conqueror target builds with no new warnings; `ctest` passes (`check_plat` too); a quick run on the
fixture with the preview log: each `editor` entry of `expected.json` shows `frame` or `blank` and then `editor` or
`big`, never `classic`; each `classic` entry shows only `classic`, never `frame` or `editor` (except `fake.txt`,
which is `NAME_TEXT`: it may show `frame` until its sniff result, at most two frames). Open `big.log` in the
preview, press "Open in editor": the Editor tab shows the same view with Go to line and Find. Make a change in a
preview editor of a small file, move the focus: the toast says that the document stays open in the editor.

### Step 4 (normal): the visual checks, the frame times and the documents

Files: `README.md`, `docs/notes/code-editor.md`, the task list, the work log, this plan (section 5).

1. Run the step 1 events script again on the new build, in Liquid and in Normal, dark and light
   (`CONQUEROR_APPEARANCE`). Keep `BARE_CAPTURE` images of `LICENSE`, `.gitignore`, `table.dat`, `big.log`,
   `pic.png`, `blob` and an entry in `pack.zip`, and a `BARE_RECORD` of the fast moves. Look at them: no large
   icon for a text file, no editor frame for a binary file, the empty frame has the file name.
2. Measure with `CONQUEROR_FRAMETIMES` during 200 fast Down presses (40 ms apart) through the fixture and through
   a folder of `tools\make_fixture.ps1 -Count 2000 -Variety`. Report the median and the worst UI pass and interval, and the
   frame when the focus leaves `big.log` (the join of section 2.4). Compare with the numbers in README.md.
3. Check an empty folder, a nested folder, an invalid path, Back and Up with the preview pane open (the project rules).
4. README.md: `CONQUEROR_PREVIEW_LOG`, and in the Code editor section: every text file shows the editor in the
   preview pane, the decision by content, large files in the read-only view in the pane, the archive limit of 16 MB.
   `docs/notes/code-editor.md`: the same in its preview part, and remove "large file in the preview pane shows a
   notice" where it says so.
5. Write section 5 (after the fix). Mark the task list item `[x]`. Add the work log entry (what changed, the list
   from step 1, the frame times, the known limits). Do not commit.

Checks: the captures and the recording show the expected states; the frame-time numbers are in the work log; close
every test Conqueror window by its process id; remove nothing outside `%TEMP%`.

## 5. Findings

(Step 1 writes the list before the fix. Step 4 writes the result after the fix.)

### 5.1 Before the fix (step 1)

Method: `tools\make_preview_fixture.ps1`, then Conqueror on the fixture with `CONQUEROR_PREVIEW_LOG` and a
`BARE_EVENTS` script (Alt+P, then Down through all 33 entries). The run used `BARE_RECORD`, so the clock is fixed
at 60 frames each second. The three `BARE_CAPTURE` images (LICENSE, app.vue, blob) agree with the log. In the log,
"classic" for a text file means the large icon.

Slow moves (400 ms between keys). The state is the sequence in the log:

- Large icon during the delay and the load, then the editor (120 ms delay plus 30 ms for the load): `.editorconfig`,
  `.env`, `.gitignore`, `all.sln`, `app.svelte`, `app.vue`, `build.gradle`, `dir.props`, `Dockerfile`, `film.srt`,
  `fix.diff`, `fix.patch`, `index.php`, `LICENSE`, `main.swift`, `Makefile`, `notes.unknownext`, `paper.tex`,
  `proj.vcxproj`, `tool.rb`. These are all unknown names (no extension in the `text_ext()` list).
- Editor frame at once (no large icon): `big.log` (opening, then the editor with the large-file view), `expected.json`,
  `fake.txt` (the frame and "Opening", then the notice for a binary file), `min.js` (the frame, then the notice
  for a long line).
- Never the editor (the large icon stays): `model.obj` and `table.dat` (both text; the name is in `binary_ext()`).
  The binary files `blob`, `blob.bin`, `pic.png`, `tool.exe` and `pack.zip` also stay classic, as they must.
- A file that must show the editor and does not: `model.obj`, `table.dat`.

Fast moves (40 ms between keys): the focus never stays for 120 ms. Every unknown name shows only the large icon, and
the known names (`big.log`, `expected.json`, `fake.txt`, `min.js`) show only the empty editor frame. No file loads.
The pane flickers between the large icon and the empty editor frame.

Archive: in `pack.zip` (opened as a tab), no entry showed the editor in the first 400 ms. Each entry showed the
classic preview. The fixed clock did not let the extraction job finish, so the time of the editor after the
extraction is not measured here. Step 4 measures it on the real clock.

Large file: `big.log` (41.9 MB) shows the editor frame, then the large-file view. `ui_coder.c` shows a notice
text, not the lines, in the pane. Step 3 changes this.

Not measured here: the "during the load" time of a slow disk (the fixture files are on a fast disk).

### 5.2 After the fix (step 4)

Method: the same fixture and the same `BARE_EVENTS` script as in 5.1, on `build-m10-preview` (Release). Four looks:
Liquid and Normal, each dark and light. Each capture used a new `CONQUEROR_STATE_DIR` in `%TEMP%`.

Slow moves (400 ms): each text entry shows `frame`, then `opening`, then `editor` (or `big` for `big.log` and
`min.js`). No text entry shows `classic`. This includes `.editorconfig`, `.env`, `.gitignore`, `all.sln`, `app.vue`,
`app.svelte`, `LICENSE`, `Makefile`, `Dockerfile`, `model.obj`, `table.dat` and `notes.unknownext`.
`blob`, `blob.bin`, `fake.txt`, `pic.png`, `pack.zip` and `tool.exe` show only `classic`.
`fake.txt` shows `classic` only, because the prefetch gave its verdict before the focus came.

Fast moves (one Down each 3 frames, 50 ms on the fixed clock): text names show only `frame`, binary names show
only `classic`, and no entry loads. The `BARE_RECORD` run (`fast.mp4`, 300 frames) agrees with the log. The review
fix looked at each frame from 38 to 157 of the preview pane. Each text name shows the header and the empty frame
in all its frames, with no large icon and no flicker. `blob`, `blob.bin`, `fake.txt`, `pack.zip`, `pic.png` and
`tool.exe` show the classic preview. At the end, `tool.rb` shows its text in the editor.

Captures (looked at): `LICENSE` (editor with text), `.gitignore`, `table.dat` (editor with text, although the name
is a data file), `big.log` (name, size, "Large file: read-only." and the numbered lines, no tools row), `min.js`
(the same view, one long line), `pic.png` (picture, no editor frame), `blob` (classic with the large icon, no editor
frame), and an entry of `pack.zip` (`app.vue`: "Read-only: this is a copy from the archive." and the text). The
empty frame (a capture 3 frames after the focus change) has the file name, the size, the time and an empty
editor surface. All four looks are correct. Files are in `%TEMP%\cq-m10s4`.

Archive on the real clock: `app.vue` in `pack.zip` showed `frame`, then `editor` 128 ms later.
`notes.unknownext` in the archive shows `blank` for about 100 ms, then `frame`.

Frame times (real clock, `CONQUEROR_FRAMETIMES`, 200 Down presses 40 ms apart, 200 frames per second):

| Folder | UI pass, median | UI pass, worst | Interval, median | Interval, worst |
|---|---|---|---|---|
| The preview fixture (33 entries, up and down) | 0.18 ms | 4.4 ms | 5.0 ms | 5.6 ms |
| `make_fixture.ps1 -Count 2000 -Variety`, folder `big` | 0.20 ms | 4.4 ms | 5.0 ms | 8.7 ms |

The 4.4 ms passes occur at the same two frames in both runs, about each 600 frames, and not at a press. No pass
is more than 8 ms. Focus leaving `big.log` (the UiBig join; 3 runs after a 750 ms stay): UI pass 0.55 to 0.66 ms,
worst interval 20.7 ms in 2 runs and 5.3 ms in 1 run. The 20 ms interval is the first frame after an idle time,
and not the join. The cost is below the 8 ms limit, so the `edbig` threading is unchanged.

Navigation with the pane open: an empty folder (no selection, the pane says "Select a file to preview it"), a
nested folder (`text`, then `expected.json` shows the editor), Up (the pane goes empty), Back (the pane shows the
editor again for the same file) and an invalid path (the toast says Home opened, the pane is empty). No crash, and
every run ended with exit code 0.

Limits: the archive copy goes to a new folder each time, so the cache never hits for archive entries. A large file
whose 64 KB sample is binary can show the empty view for one frame before the classic preview. The slow-disk load
time is not measured.
