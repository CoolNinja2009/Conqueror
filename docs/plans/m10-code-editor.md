# Plan: Milestone 10, code editor

Task: the task list, Milestone 10, "Bare text editor in the preview pane and `:coder`".
Specification: PRODUCT_SPEC.md, "Code editor", and the `:coder [file]` row of "Bare commands in the address bar".
Follow-up task (not this plan): "Safe saving". Section 2.10 gives the seams that this plan leaves for it.
Fixtures: `tools/make_text_fixture.ps1` (the main session writes it; do not change it).

Rules for each step: change only the files that the step names. Make small, exact edits. Read a file again
immediately before you edit it. Do not commit. Use the build folder `build-m10-editor` only.

## 1. What exists now

- Bare has a full editor. `bare_editor(doc, ...)` in `..\Bare\include\bare.h` draws a `BareDoc`
  (`..\Bare\src\core\doc.c`, `doc_edit.c`, `doc_view.c`). It has undo and redo, many carets, line numbers, soft
  wrap, automatic indentation, bracket matching, a find bar (plain text), a replace bar and "go to line".
- The Bare highlighter colours one line from the line text and an `int` state. It does not get the line number.
- `bare_doc_load` and `bare_doc_save` use `fopen` with a narrow path. Conqueror must not use them.
- A `BareDoc` keeps a UTF-8 BOM and one line-ending style (LF or CRLF). It removes `\r` before each `\n`, so a
  file with mixed line endings does not survive a save. Bare has no "mark as saved" function.
- The Bare editor has no accessibility role. Bare has no function that refuses a window close.
- Conqueror: `ui_preview` in `src/ui_panels.c` shows the first 6 KB of a text file with `bare_text`. The pane is
  300 px wide. `text_ext` decides which files are text.
- Conqueror: `LocKind` is `LOC_HOME`, `LOC_DIR`, `LOC_THISPC`. Much code reads `t->kind`. Each window is one
  process ("Move tab to a new window" starts a new process).
- Conqueror: commands are rows of `table[]` in `src/ui_commands.c`, with ids in `src/ui_commands.h`.
- Conqueror: `plat_file_*`, `plat_dir_*`, `plat_move`, `plat_thread_*`, `PlatLock` and `plat_perf_counter` exist.
  No function calls `ReplaceFileW`.
- `splorer_core` has no Bare. The headless tests link it.
- SQLite, ripgrep and 7-Zip come from `FetchContent` with a pinned URL and `URL_HASH` in `CMakeLists.txt`.
  License notices go into the installer through the `splorer_notices` list in `cmake/packaging.cmake`.

## 2. Design decisions

### 2.1 Layers

| Layer | Where | Links | Contents |
| --- | --- | --- | --- |
| Bare editor | `..\Bare` | none new | The text view, the gutter, styled runs, the find bar, the minimap. No tree-sitter and no PCRE2. |
| Third parties | `cmake/editor.cmake` | | `conq_treesitter` (tree-sitter and the grammars) and PCRE2 (8-bit, static). |
| Editor core | `src/ed/` (library `conq_editor`) | `splorer_core`, `conq_treesitter`, PCRE2 | File model, safe save, regular expressions, folder search, syntax, hex reader. No Bare, so headless tests link it. |
| Editor UI | `src/ui_coder.c`, `src/ui_coder_find.c`, `src/ui_hex.c` | `conq_editor`, `bare` | The preview-pane editor, the Editor tab, the sheets, the commands. |

Bare stays free of tree-sitter and PCRE2. Bare gets general hooks, and Conqueror gives the callbacks.

### 2.2 Additions to Bare (general capabilities)

Add these to `include/bare.h`. Keep the names unless a name collides.

1. **Saved state and BOM.** `bool bare_doc_bom(const BareDoc *)`, `void bare_doc_set_bom(BareDoc *, bool)`,
   `void bare_doc_mark_saved(BareDoc *)`. `bare_doc_mark_saved` sets `saved_state = state` and stops the merge of
   the last undo step, as `bare_doc_save` does.
2. **Change watcher.** One watcher for each document.
   ```c
   typedef struct BareDocChange {
       BareTextPos start, old_end, new_end;   /* the changed range, before and after */
       size_t old_bytes, new_bytes;           /* removed and inserted bytes; a line break counts as 1 */
       bool reset;                            /* the whole text was replaced (set_text, load) */
   } BareDocChange;
   typedef void (*BareDocWatcher)(void *user, const BareDocChange *change);
   void bare_doc_watch(BareDoc *doc, BareDocWatcher fn, void *user);   /* fn NULL removes it */
   ```
   Call the watcher after each raw insert and each raw delete (`insert_raw`, `delete_raw`), also for undo and
   redo, and call it with `reset` from `adopt`.
3. **Line highlighter with the line number.** New fields of `BareEditor`:
   ```c
   typedef int (*BareLineHighlighter)(void *user, const BareDoc *doc, int line, BareHighlight *out, int cap);
   BareLineHighlighter spans;  void *spans_user;
   uint64_t spans_version;     /* change it when spans can change without a document change */
   ```
   When `.spans` is set, `shape()` calls it and ignores `.highlight` and the state cache.
4. **Finder callback (regular expressions).** New flag `BARE_FIND_REGEX = 4` and a new field `.finder`.
   ```c
   typedef struct BareFinder {
       void *user;
       /* Prepares `query` for `flags`. Returns NULL, or the reason why the query is not valid. */
       const char *(*prepare)(void *user, const char *query, int flags);
       /* The first match in `line` at or after `from`. An empty match is not a match. */
       bool (*match)(void *user, const char *line, int len, int from, int *start, int *end);
       /* The text that replaces the match (groups put in). Returns the length, or -1. */
       int (*replace)(void *user, const char *line, int len, int start, int end, const char *with,
                      char *out, int cap);
   } BareFinder;
   ```
   When `.finder` is set, the find bar shows a third toggle (`.*`). When the toggle is on, `find_update`,
   `replace_one` and `replace_all` use the finder. The find bar shows the text from `prepare` when the query is
   not valid. A match stays in one line. Plain search does not change.
5. **Editor control from the app.** `void bare_editor_open(BareDoc *doc, int bar)` with `BARE_EDITOR_BAR_NONE`,
   `_FIND`, `_REPLACE`, `_GOTO` (it calls `open_bar` or `close_bars` in the next frame).
   `bool bare_editor_focused(const BareDoc *doc)` is true when the text area or one of the bars has the focus.
6. **Minimap.** New fields `.minimap` (bool) and `.minimap_width` (default 80). Draw it at the right of the text.
   One document line is 2 px high. Take the colours from the highlighter. Keep the picture in an image
   (`bare_image_from_pixels`, `bare_image_update`) and make it again only when the document version, the
   `spans_version`, the first minimap line, the size or the colours change. A rectangle shows the visible lines.
   A click or a drag moves the scroll position. With a document higher than the pane, the minimap scrolls in
   proportion.
7. **Accessibility of the editor.** New field `.label`. The text area gets `BARE_ROLE_EDIT`, the label,
   `read_only`, and the text of the caret line as its value (1 KB maximum).
8. **Close guard** (`src/bare.c`). `void bare_window_guard_close(bool on)` and `bool bare_window_close_asked(void)`.
   With the guard on, `BARE_EVENT_QUIT` does not set `app.quit`. It sets a flag that `bare_window_close_asked`
   returns true for, one time. `bare_window_close()` always closes.

### 2.3 Third parties

Pinned versions (the newest release tags on 2026-12-17):

| Component | Version | Source | License |
| --- | --- | --- | --- |
| tree-sitter | 0.27.3 | `https://github.com/tree-sitter/tree-sitter/archive/refs/tags/v0.27.3.tar.gz` | MIT |
| tree-sitter-c | 0.24.2 | `tree-sitter/tree-sitter-c`, tag `v0.24.2` | MIT |
| tree-sitter-cpp | 0.23.4 | `tree-sitter/tree-sitter-cpp`, tag `v0.23.4` | MIT |
| tree-sitter-json | 0.24.8 | `tree-sitter/tree-sitter-json`, tag `v0.24.8` | MIT |
| tree-sitter-markdown | 0.5.4 | `tree-sitter-grammars/tree-sitter-markdown`, tag `v0.5.4` (block and inline grammars) | MIT |
| tree-sitter-python | 0.25.0 | `tree-sitter/tree-sitter-python`, tag `v0.25.0` | MIT |
| tree-sitter-javascript | 0.25.0 | `tree-sitter/tree-sitter-javascript`, tag `v0.25.0` | MIT |
| tree-sitter-rust | 0.24.2 | `tree-sitter/tree-sitter-rust`, tag `v0.24.2` | MIT |
| tree-sitter-bash | 0.25.1 | `tree-sitter/tree-sitter-bash`, tag `v0.25.1` | MIT |
| tree-sitter-yaml | 0.7.2 | `tree-sitter-grammars/tree-sitter-yaml`, tag `v0.7.2` | MIT |
| tree-sitter-lua | 0.5.0 | `tree-sitter-grammars/tree-sitter-lua`, tag `v0.5.0` | MIT |
| PCRE2 | 10.50 | `https://github.com/PCRE2Project/pcre2/releases/download/pcre2-10.50/pcre2-10.50.tar.gz` | BSD-3-Clause WITH PCRE2-exception |

- Bash is the shell grammar. The PowerShell grammar is not from a tree-sitter organisation, so it waits.
- Put all of this in a new file `cmake/editor.cmake`. Add one `include(cmake/editor.cmake)` line to
  `CMakeLists.txt`, after the SQLite block. This keeps the edit of the shared file small.
- Each `FetchContent_Declare` has `URL`, `URL_HASH SHA256=...`, `DOWNLOAD_EXTRACT_TIMESTAMP ON` and
  `SOURCE_SUBDIR conq-no-cmake`. The last option is necessary: these archives have a `CMakeLists.txt`, and
  `FetchContent_MakeAvailable` must only extract them. Their targets and install rules must not enter the build.
- Find each hash this way: configure one time with a wrong hash, read the hash that CMake reports, and compare it
  with `certutil -hashfile` on the downloaded archive. For PCRE2, compare it also with the digest that the GitHub
  release page shows. Write the version, the URL and the hash source in `THIRD_PARTIES.md`.
- `conq_treesitter` (static): `lib/src/lib.c` of tree-sitter (include folders `lib/include` public, `lib/src`
  private) and, for each grammar, `src/parser.c` and `src/scanner.c` when it exists. Markdown has two grammars:
  `tree-sitter-markdown/src` and `tree-sitter-markdown-inline/src`. Compile with `/W0` (MSVC) or `-w`.
- PCRE2: `add_subdirectory(${pcre2_SOURCE_DIR} ${pcre2_BINARY_DIR} EXCLUDE_FROM_ALL)` with these cache values set
  first: `PCRE2_BUILD_PCRE2_8 ON`, `PCRE2_BUILD_PCRE2_16 OFF`, `PCRE2_BUILD_PCRE2_32 OFF`, `PCRE2_SUPPORT_JIT OFF`,
  `PCRE2_SUPPORT_UNICODE ON`, `PCRE2_BUILD_PCRE2GREP OFF`, `PCRE2_BUILD_TESTS OFF`, `BUILD_SHARED_LIBS OFF`,
  `BUILD_STATIC_LIBS ON`. Link the 8-bit static target. JIT stays off: the app makes no executable memory.
  If the install tree gets PCRE2 files, or if the configure step fails, build the library from the file list in
  `NON-AUTOTOOLS-BUILD` of the archive, as `sqlite3` is built.
- Queries: `tools/embed_queries.cmake` reads each query file as hexadecimal and writes
  `${CMAKE_BINARY_DIR}/gen/ed_queries.c` with one `const unsigned char` array for each query. Do not use string
  literals: MSVC limits their length. Follow the `highlights` list in each grammar's `tree-sitter.json` (C++ adds
  its query after the C query). Use `queries/tags.scm` for symbols when the grammar has it. Conqueror's own
  symbol queries are in `src/ed/queries/` (Markdown headings, JSON and YAML top-level keys, Bash and Lua
  functions).
- Notices: `cmake/editor.cmake` sets `conq_editor_notices` (entries `"<license file>|<name>.txt"` for tree-sitter,
  each grammar and PCRE2's `LICENCE.md`). `cmake/packaging.cmake` gets one line after the `set(splorer_notices`
  block: `list(APPEND splorer_notices ${conq_editor_notices})`.

### 2.4 Document model and file safety (`src/ed/edfile.h`)

```c
typedef enum EdEncoding { ED_ENC_UTF8, ED_ENC_UTF16LE, ED_ENC_UTF16BE, ED_ENC_UNKNOWN } EdEncoding;
typedef enum EdEol { ED_EOL_NONE, ED_EOL_LF, ED_EOL_CRLF, ED_EOL_CR, ED_EOL_MIXED } EdEol;
typedef enum EdKind { ED_KIND_TEXT, ED_KIND_HEX, ED_KIND_TOO_LARGE, ED_KIND_ONLINE_ONLY, ED_KIND_ERROR } EdKind;
enum { ED_RO_ENCODING = 1, ED_RO_EOL = 2, ED_RO_ATTR = 4, ED_RO_LINKS = 8, ED_RO_COPY = 16 };   /* why read-only */
typedef struct EdFileInfo {            /* what the disk had when the file was read or saved */
    PlatFileInfo disk;                 /* identity, size, times, attributes, link count */
    uint64_t hash;                     /* FNV-1a 64 of all bytes */
    EdEncoding encoding; bool bom; EdEol eol; bool final_newline;
    int longest_line;                  /* bytes */
    uint32_t read_only;                /* ED_RO_* bits; 0: the document can be saved */
    EdKind kind;
} EdFileInfo;
```

Limits (constants in `edfile.h`, so the follow-up task can change them):
`ED_TEXT_MAX` 16 MB, `ED_LINE_MAX` 32,768 bytes, `ED_SYNTAX_MAX` 2 MB, `ED_DOCS_MAX` 32 open documents.

Classification (`edfile_classify`, a pure function over the bytes):

- A file with the attribute `RECALL_ON_DATA_ACCESS`, `RECALL_ON_OPEN` or `OFFLINE` is `ED_KIND_ONLINE_ONLY`. Do
  not read it: a read downloads it.
- A file larger than `ED_TEXT_MAX` is `ED_KIND_TOO_LARGE`. The UI offers the hex view.
- UTF-16 with a BOM is text. The loader converts it to UTF-8 for the display. It is read-only (`ED_RO_ENCODING`).
- A NUL byte, or a line longer than `ED_LINE_MAX`, gives `ED_KIND_HEX`.
- Bytes that are not valid UTF-8 give `ED_ENC_UNKNOWN`: Bare shows U+FFFD, and the document is read-only.
- Mixed line endings, or a CR without an LF, give `ED_RO_EOL`: Bare cannot keep them.
- The read-only attribute gives `ED_RO_ATTR`. More than one hard link gives `ED_RO_LINKS`. A copy from an
  archive (`ui_arc_preview_path`) gives `ED_RO_COPY`.
- Thus a document can be saved only when it is valid UTF-8 with one line-ending style. For such a document,
  "load, then save without a change" gives the same bytes. A test proves this.

Loader (one worker thread, `edload_*`): the UI gives a path and gets a ticket. The worker reads the file in
1 MB parts into a heap buffer, checks a cancel flag between the parts, classifies the bytes and calls the wake
function. The UI takes the result with the ticket. A ticket that the UI cancelled is dropped, and
`plat_file_cancel_io` stops a slow read. The UI thread never reads a file body. The worker opens files with
`PLAT_OPEN_READ | PLAT_SHARE_ALL | PLAT_OPEN_SEQUENTIAL` and keeps no handle after the read.

Save (`edfile_save_lines`, called on the UI thread; 16 MB maximum):

1. Open the target and get its final path (`plat_file_final_path`). Save to the final path, so a link stays a link.
2. Stop if the target now has the read-only attribute or more than one hard link.
3. Stop and report "changed on disk" if the size or the written time is different from `EdFileInfo.disk`. The
   UI then asks (section 2.9). The follow-up task adds reload and compare.
4. Make a temporary file in the same folder with `PLAT_CREATE_NEW`: `<name>.~conq-<pid>-<n>.tmp`. Do not make it
   hidden or temporary: the replacement can give its attributes to the target.
5. Write the BOM (if the document has one), then each line and its line ending, through a 64 KB buffer. Flush
   (`plat_file_flush`). Close. Check the size.
6. Replace the target with a new function `PlatErr plat_replace_file(const PlatChar *target, const PlatChar *replacement)`
   in `src/plat/plat_file.h` and `src/plat/win/file.c`. It calls `ReplaceFileW` without a backup file, so the
   target keeps its ACL, attributes, creation time and alternate data streams (the mark of the web). If the
   target does not exist, use `plat_move` without replace. If the volume does not support the call
   (`ERROR_INVALID_FUNCTION`, `ERROR_NOT_SUPPORTED`), use `plat_move` with `PLAT_MOVE_REPLACE | PLAT_MOVE_WRITE_THROUGH`.
7. If a step fails: delete the temporary file, keep the original, keep the document "modified", show the reason.
   Never write into the original file directly.
8. After success: read the new `PlatFileInfo`, store the new `EdFileInfo`, call `bare_doc_mark_saved`.

`edfile_save_lines` gets the lines through a callback (`const char *(*line)(void *user, int i, int *len)`), so the
core does not need Bare and a test can call it.

Indentation: `ed_detect_indent` reads the first 2,000 lines. It gives tabs or spaces and the width (2, 3, 4 or
8; the default is 4 spaces). The UI passes the result to `.spaces` and `.tab_size`.

### 2.5 Regular expressions and folder search (`src/ed/edsearch.h`)

- `EdRegex *edregex_compile(const char *query, int flags, char *err, int cap)`. The flags are `ED_FIND_CASE` 1,
  `ED_FIND_WORD` 2, `ED_FIND_REGEX` 4 (the same values as `BARE_FIND_*`). Without `ED_FIND_REGEX` the query is
  quoted (`\Q...\E`, with `\E` in the query handled). `ED_FIND_WORD` puts `\b(?:` and `)\b` around the pattern.
  Options: `PCRE2_UTF | PCRE2_MATCH_INVALID_UTF | PCRE2_NEVER_BACKSLASH_C`, and `PCRE2_CASELESS` without
  `ED_FIND_CASE`.
- Limits on each `EdRegex`: match limit 2,000,000, depth limit 2,000, heap limit 16 MB, pattern length 255,
  parentheses nest limit 250. A match that reaches a limit is "no match", and the object records "stopped".
- `edregex_match(re, s, len, from, &start, &end)` and `edregex_substitute(...)` (`pcre2_substitute` with
  `PCRE2_SUBSTITUTE_MATCHED | PCRE2_SUBSTITUTE_REPLACEMENT_ONLY | PCRE2_SUBSTITUTE_EXTENDED`; `$1`, `${name}`).
  One `EdRegex` belongs to one thread.
- The UI gives a `BareFinder` that calls these three functions. `prepare` also sets a time limit of 250 ms for
  one pass through the document. After the limit, `match` returns false and the bar shows "The pattern is too slow."
- A match is in one line. A pattern cannot match a line break. This is a limit of version one.

Folder search (`edfind_*`, one worker thread for each search):

- It reads the folder and its subfolders with `plat_dir_*`. It does not follow reparse points. The depth limit
  is 64.
- It does not read: online-only files, files larger than 16 MB, files with a NUL byte in the first 8 KB, files
  that are not valid UTF-8, and hidden or system items when "show hidden" is off. It counts them as skipped.
- It matches line by line on the raw bytes. It stores, for each file: path, size, written time, hash and the
  matches (line, column, length, 200 bytes of the line). The limits are 50,000 matches in total and 5,000 for
  each file.
- Results go into block lists (blocks of 1,024 items that never move) under a `PlatLock`. The UI reads only the
  items below the count that the worker published. `edfind_cancel` sets an atomic flag. `edfind_free` joins the
  thread.

Folder replace (`edreplace_*`, one worker thread, started only from the review sheet):

- For each selected file: read it again, and compare the size, the written time and the hash with the search
  result. If one is different, skip the file ("changed").
- Replace inside the lines on the raw bytes. All other bytes stay as they are, so the BOM and mixed line endings
  survive.
- Write with the save path of section 2.4 (temporary file, then `plat_replace_file`).
- The UI gives the list of files that are open with changes that are not saved. The worker skips them. After the
  job, the UI loads again each open document that has no changes and that the job replaced.
- Each file gets an outcome: replaced (count), skipped (reason) or failed (reason). There is no undo for a
  folder replace in this step. The review sheet says so.

### 2.6 Syntax (`src/ed/edsyntax.h`)

```c
typedef struct EdText { void *user; int (*count)(void *user);
                        const char *(*line)(void *user, int line, int *len); } EdText;
typedef struct EdSpan { int start, end; uint8_t tok; } EdSpan;   /* tok: ED_TOK_* */
const EdLang *edlang_for(const char *name, const char *first_line);   /* by extension, then by "#!" */
const char *edlang_name(const EdLang *), *edlang_comment(const EdLang *), *edlang_pairs(const EdLang *);
EdSyntax *edsyntax_new(const EdLang *lang);
void edsyntax_reset(EdSyntax *s);
void edsyntax_edit(EdSyntax *s, const EdText *t, int start_line, int start_col, int old_end_line, int old_end_col,
                   int new_end_line, int new_end_col, size_t old_bytes, size_t new_bytes);
bool edsyntax_work(EdSyntax *s, const EdText *t, double budget_ms);   /* true: call again in the next frame */
uint64_t edsyntax_version(const EdSyntax *s);
int edsyntax_spans(EdSyntax *s, const EdText *t, int line, EdSpan *out, int cap);
int edsyntax_symbols(EdSyntax *s, const EdText *t, EdSymbol *out, int cap);   /* name, kind, line, column */
void edsyntax_free(EdSyntax *s);
```

- All tree-sitter work is on the UI thread, with a time budget. There is no parser thread, so the `BareDoc` is
  read by one thread only. `edsyntax_work` calls `ts_parser_parse_with_options` with a progress callback that
  stops the parse after `budget_ms` (4 ms). The next call continues the parse. A change of the text before the
  end calls `ts_parser_reset`. Read `lib/include/tree_sitter/api.h` of the pinned version for the exact names.
- The parser reads the text through `TSInput`: for a point (row, column) it gives the rest of the line, then
  `"\n"`. It does not copy the document.
- `edsyntax_edit` computes the start byte as the sum of the line lengths (plus 1 for each line) above the start
  line. It then calls `ts_tree_edit`. More than 64 edits between two `edsyntax_work` calls give a reset.
- Spans: on a request for a line that is not in the cache, run the highlight query for 128 lines from that line
  (`ts_query_cursor_set_point_range`) and keep the result. A new tree clears the cache and increases the version.
  For one node, the later pattern wins (as `tree-sitter-highlight` of this version does; a test proves it with
  a C function call). Evaluate `#eq?`, `#not-eq?`, `#match?`, `#not-match?` and `#any-of?` (use `EdRegex` for
  `#match?`). Treat `#is-not? local` as true and `#is? local` as false. Set the match limit to 256.
- Capture names map to tokens by their first parts: `keyword`, `string`, `comment`, `number`, `type`,
  `function`, `constant`, `property`, `operator`, `punctuation`, `tag`, `attribute`, `escape`, `variable.builtin`,
  and the Markdown names (`markup.heading`/`text.title`, emphasis, strong, link, raw). All others are plain.
- Markdown: the block grammar is the main tree. One second tree uses the inline grammar with
  `ts_parser_set_included_ranges` on all `inline` nodes. Code in fences is not highlighted in this step.
- No syntax for a document larger than `ED_SYNTAX_MAX`. A query that does not compile gives plain text and a log
  line.
- Extensions: C `.c .h`; C++ `.cpp .cc .cxx .hpp .hh .hxx`; JSON `.json`; Markdown `.md .markdown`; Python
  `.py .pyw`; JavaScript `.js .mjs .cjs .jsx`; Rust `.rs`; Bash `.sh .bash` and `#!` lines with `sh` or `bash`;
  YAML `.yml .yaml`; Lua `.lua`.

### 2.7 User interface

**The Editor tab is not a `Tab` object.** `LocKind` does not change. `ui_coder.c` owns the open documents and a
flag "shown". When the flag is set, `ui_main` draws the editor workspace in place of the folder, and `ui_preview`
draws nothing. The tab strip (`ui_titlebar` in `src/ui_chrome.c`) shows one more tab, "Editor", after the folder
tabs when a document is open or the workspace is shown. `active_tab()` stays the folder tab below, so relative
paths in `:coder file` and all other commands keep a valid folder. A click on a folder tab, Ctrl+1 to Ctrl+9 and
Ctrl+Tab hide the workspace. Ctrl+Tab includes the Editor tab in its cycle. One process has one workspace.

Workspace layout, top to bottom:

1. Document tabs (role tab list): name, a dot when the document has changes, a close button. Middle click closes.
2. Tool row: Save, Find, Find in folder, Go to symbol, Word wrap, Minimap, Hex view. Each button calls `ui_cmd`.
3. Body: the folder search panel (320 px, optional), then the `bare_editor`, the hex view or a notice.
4. Status line: line and column, language, encoding and BOM, line endings, indentation, and why the document is
   read-only.

The editor sits on a stable surface (`L.field`), also in Liquid. Syntax colours are two tables in `ui_coder.c`
(light and dark) with a contrast of 4.5:1 or more on that surface. With high contrast on, use the text colour for
all tokens, bold for keywords and italic for comments.

**Preview pane.** For a text file, `ui_preview` calls `ui_coder_preview`. The pane keeps its width (300 px). It
shows: a header row (name, the dot, Save, "Open in editor"), one line of metadata (size and date), and the editor
with wrap on, line numbers off and no minimap. Rules:

- A file is a candidate when `text_ext` knows its extension (add the extensions of section 2.6), or when its
  extension is unknown, its size is 16 MB or less and the first 8 KB have no NUL byte. Pictures and videos keep
  their present preview.
- Request the load 120 ms after the focus stops on a file. Cancel the ticket when the focus moves.
- A preview document without changes is freed when the focus moves.
- A preview document with changes is never dropped and never saved automatically. When the focus moves, it
  becomes an open document of the workspace (the Editor tab shows, with the dot), and a toast says so.
- The same file gives the same document: compare the file identity (`plat_same_file`), then the path.
- A binary file, a file that is too large and an online-only file show a notice in the pane, not the editor.

**Keyboard.** `main.c` treats a focused editor as a field (`bare_editor_focused`): the file-list keys (Delete,
F2, type-to-select, Ctrl+Z for file undo) do nothing while an editor has the focus or the workspace is shown.
F6 also stops at the preview editor. Escape in the editor gives the focus back to the file list (preview) or
stays (workspace).

**Changes that are not saved.**

- Close of a document with changes: a sheet with Save, Don't save, Cancel.
- Close of the window: `main.c` turns the close guard on while a document has changes. When
  `bare_window_close_asked()` is true, show the workspace and a sheet with Save all, Don't save, Cancel. Call
  `bare_window_close()` only after Save all succeeds or after Don't save.
- "Move tab to a new window" moves a folder tab only. The workspace stays.

**Hex view (`src/ui_hex.c`, `src/ed/edhex.c`).** Read-only. A row shows the offset, 16 bytes and their ASCII
text. The view shows a window of 4 MB (262,144 rows) so that scroll positions stay exact. "Previous" and "Next"
move the window, and a field takes an offset. `edhex` reads 64 KB blocks on demand and keeps 8 of them. It opens
the file for each block and closes it again, so no handle blocks a rename of the folder.

**Go to symbol.** A picker in the style of `ui_palette.c`: the symbols of the active document from
`edsyntax_symbols`, a filter field, Enter moves the caret (`bare_doc_select`, which also scrolls).

**Folder search panel (`src/ui_coder_find.c`).** A query field, a replace field, toggles (match case, whole
word, regular expression), the folder, the progress, and the results as a virtual list grouped by file. Enter or
a click on a result opens the file at the line. "Replace all…" opens the review sheet: the number of files and
matches, a check box for each file, and before and after text for the first matches of each file. Only the Run
button of the sheet starts the replace job. A result sheet lists the outcome of each file.

### 2.8 Commands (rows in `src/ui_commands.c`)

| Id | Words | Title | Keys | Arguments |
| --- | --- | --- | --- | --- |
| `UC_CODER` | `coder` | Open the editor | | `file` (path, optional) |
| `UC_CODER_SAVE` | `coder save` | Save | Ctrl+S | |
| `UC_CODER_CLOSE` | `coder close` | Close document | Ctrl+W | |
| `UC_CODER_NEXT` | `coder next` | Next document | Ctrl+PgDn | |
| `UC_CODER_PREVIOUS` | `coder previous` | Previous document | Ctrl+PgUp | |
| `UC_CODER_FIND` | `coder find` | Find in document | Ctrl+F | |
| `UC_CODER_REPLACE` | `coder replace` | Replace in document | Ctrl+H | |
| `UC_CODER_GOTO` | `coder goto` | Go to line | Ctrl+G | `line` (number, optional) |
| `UC_CODER_SYMBOL` | `coder symbol` | Go to symbol | Ctrl+Shift+O | |
| `UC_CODER_FOLDER` | `coder folder` | Find in folder | Ctrl+Shift+F | `folder` (folder, optional) |
| `UC_CODER_WRAP` | `coder wrap` | Word wrap | Alt+Z | |
| `UC_CODER_MINIMAP` | `coder minimap` | Minimap | | |
| `UC_CODER_HEX` | `coder hex` | Hex view | | |

- The keys act only while the workspace is shown or an editor has the focus. In all other states the present
  meaning of the key stays (for example Ctrl+W closes a tab, Ctrl+Shift+F opens the global search).
- `coder find`, `coder replace` and `coder goto` call `bare_editor_open`, so the command and the editor key use
  the same bar. With a number, `coder goto` moves the caret directly.
- `:coder` with a folder gives the message "Name a file to open it in the editor."
- A command that needs a document shows "Open a file in the editor first." and returns false.
- Before you set `CMD_CHANGES_FILES` on `coder save`, read how `cmd.c` and `ui_cmdline.c` use the flag. Set it
  only if Ctrl+S then still saves without a sheet.
- The context menu of a file gets "Open in editor" (`ui_cmd_on(UC_CODER, ...)`), below "Open with Code".
- The folder replace has no command with a replacement argument. It always goes through the review sheet.

### 2.9 Wording

Step 4 writes these strings to `docs/notes/m10-wording.md` (the format of `docs/notes/m5-wording.md`). Use them
exactly. Sentence case, no exclamation marks.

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

### 2.10 Seams for the "Safe saving" task

- `EdFileInfo` keeps the encoding, the BOM, the line endings, the final newline, the identity, the size, the
  written time and the hash. External-change detection compares a new `plat_path_info` with it.
- All read-only reasons are bits of `EdFileInfo.read_only`. The follow-up task removes `ED_RO_ENCODING` and
  `ED_RO_EOL` when it can write those forms.
- All writes go through `edfile_save_lines` and `plat_replace_file`. The follow-up task adds the conversion at
  the write step and the crash test there.
- The size limits are constants in `edfile.h`. `EdKind` has room for a large-file mode.
- The loader is the only reader. A change of the read method (a mapped file, parts) stays inside it.

## 3. Steps

### Step 1. Bare: hooks for the editor (hard: Bare internals)

Files (all in `..\Bare`): `include/bare.h`, `src/core/doc.h`, `src/core/doc.c`, `src/core/doc_edit.c`,
`src/core/doc_view.c`, `src/bare.c`, `tests/test_doc.c`, `docs/ARCHITECTURE.md`, `docs/GUIDE.md`.

1. Read `..\Bare\CLAUDE.md` first and obey it.
2. Add items 1 to 8 of section 2.2. Keep each default at zero, so present callers do not change.
3. Keep the find code testable without a frame: put the "all matches" pass and the "replace all" pass in
   functions that a test can call with a stub finder.
4. Update the editor part of `docs/ARCHITECTURE.md` and the editor options in `docs/GUIDE.md`.

Checks:

- Configure Bare in its own folder: `cmake -S ..\Bare -B ..\Bare\build-m10-editor -G "Visual Studio 17 2022" -A x64`,
  build Release, run `ctest --test-dir ..\Bare\build-m10-editor -C Release`. All tests pass.
- New tests in `tests/test_doc.c`: the watcher values for an insert in a line, an insert with line breaks, a
  delete across lines, undo, redo and `bare_doc_set_text`; `bare_doc_mark_saved` with `bare_doc_modified` and
  undo; the BOM functions; `.spans` gets the correct line numbers and wins over `.highlight`; a stub finder gives
  matches of different lengths, an invalid query shows its text, and "replace all" puts a group in; the minimap
  option does not change the text layout width by more than its width; `bare_editor_open` opens each bar.
- Build Conqueror in `build-m10-editor`. The present Conqueror tests pass.
- The close guard has no headless test if `bare.c` has no test harness. Then check it in step 4 and say so in
  the work log.

### Step 2. Third parties: tree-sitter, grammars, PCRE2, notices (hard: build and installer)

Files: `cmake/editor.cmake` (new), `tools/embed_queries.cmake` (new), `CMakeLists.txt` (one `include` line, and
the test name in the `foreach` list), `cmake/packaging.cmake` (one line), `THIRD_PARTIES.md`,
`src/ed/queries/*.scm` (new), `tests/test_edlibs.c` (new).

1. Write `cmake/editor.cmake` as section 2.3 says. Define the libraries `conq_treesitter` and `conq_editor`.
   In this step `conq_editor` has only the generated `ed_queries.c`.
2. Write the own symbol queries.
3. Add rows to the "Used now" table of `THIRD_PARTIES.md`: tree-sitter, one row for the grammars (each with its
   version), PCRE2. Give the license and "fetched by CMake, checked against its SHA-256".
4. Add the notices line to `cmake/packaging.cmake`.
5. Write `tests/test_edlibs.c`: for each grammar, `ts_parser_set_language` succeeds, each embedded query compiles
   (`ts_query_new`), and a small source parses without an error node. PCRE2 compiles a pattern with a Unicode
   class and matches UTF-8 text. `pcre2_config` reports that JIT is off.

Checks:

- A new configure of `build-m10-editor` downloads each archive and accepts each hash. A wrong hash fails.
- `cmake --build build-m10-editor --config Release` and `ctest --test-dir build-m10-editor -C Release` pass.
- `cmake --install build-m10-editor --config Release --prefix %TEMP%\conq-m10-install`: the `licenses` folder has
  one file for tree-sitter, one for each grammar and one for PCRE2. No header, library or CMake file of a third
  party is in the tree. Delete the folder afterwards.
- Record the size of `Conqueror.exe` before and after in the work log.
- Other sessions change `CMakeLists.txt`, `THIRD_PARTIES.md` and `cmake/packaging.cmake`. Read each again
  immediately before the edit, and do not move their lines.

### Step 3. Editor core in `src/ed/` (hard: threads, and file writes that can lose data)

Files: `src/ed/edfile.h`, `edfile.c`, `edsearch.h`, `edsearch.c`, `edsyntax.h`, `edsyntax.c`, `edhex.h`,
`edhex.c` (all new), `src/plat/plat_file.h`, `src/plat/win/file.c` (`plat_replace_file`), `tests/test_plat.c`
(one case), `tests/test_edfile.c`, `tests/test_edsearch.c`, `tests/test_edsyntax.c` (new), `cmake/editor.cmake`,
`CMakeLists.txt` (test names only).

1. Write the modules of sections 2.4, 2.5 and 2.6 and the hex reader of section 2.7. No Bare and no Windows
   header in `src/ed/`.
2. Each test makes its fixture in a new folder below `%TEMP%` and removes it at the end.
3. If the environment variable `CONQ_TEXT_FIXTURE` names a folder from `tools/make_text_fixture.ps1`, then
   `test_edfile` also runs over each file in it. Without the variable, that part is skipped and says so.

Checks (`ctest`):

- `test_edfile`: the classification table (UTF-8 with and without BOM, UTF-16 LE and BE, bad UTF-8, NUL, LF,
  CRLF, CR, mixed, no final newline, empty file, a line of 40,000 bytes, read-only attribute, two hard links).
  For each file that can be saved: load, save without a change, compare all bytes. Save after an edit keeps the
  BOM and the line endings. A target that another handle holds without sharing: the save fails, the original
  bytes are the same and no `.tmp` file stays. A `Zone.Identifier` stream is there after a save (read it with
  `plat_zone_id` if that function is in `plat_file.h`). A save through
  a file symbolic link keeps the link (skip the case when the test cannot make a link). A change of the file
  after the load gives "changed on disk". A cancelled load ticket gives no result. Indentation detection.
- `test_plat`: `plat_replace_file` replaces a file and keeps its creation time.
- `test_edsearch`: literal queries with `.*+?()[]\E`, case, whole word, UTF-8 text, groups in a replacement, an
  empty match, a pattern that is not valid (with its message), `(a+)+$` on 5,000 `a` then `b` ends at a limit in
  less than 1 second. Folder search on a tree with a nested folder, a hidden file, a binary file, a 17 MB file
  and a junction: the counts and the skipped counts are exact. Cancel ends the worker. Folder replace: the bytes
  outside the matches are the same (mixed line endings and BOM), a file that changed after the search is
  skipped, a file in the "open with changes" list is skipped.
- `test_edsyntax`: for each language a small source gives the expected token at named positions (keyword,
  string, comment). A C call `foo(1)` has the function token on `foo`. After an edit, the spans are equal to the
  spans of a new parse of the same text. A 1 MB C text needs more than one `edsyntax_work` call and each call
  returns in less than 20 ms. Symbols for C, Python, Markdown and JSON. A document above `ED_SYNTAX_MAX` gives no
  spans.
- `test_edhex` cases can be in `test_edfile.c`: row format, a read across two blocks, a read at the end.
- `check_plat` passes.

### Step 4. Editor UI: preview pane, Editor tab, save, commands (hard: changes that are not saved can be lost)

Files: `src/ui_coder.c` (new), `src/app.h` (declarations only), `src/ui_panels.c` (`ui_preview`, `ui_main`,
`text_ext`), `src/ui_chrome.c` (the Editor tab in the tab strip), `src/main.c` (keys, F6, close guard, start and
stop of the loader, one `ui_coder_frame()` call), `src/ui_commands.c`, `src/ui_commands.h` (the rows and cases
of section 2.8), `src/ui_context.c` ("Open in editor"), `CMakeLists.txt` (sources and `conq_editor` for the
Conqueror target), `tests/test_commands.c` (if it counts or lists commands), `docs/notes/m10-wording.md` (new).

1. Write the document registry in `ui_coder.c`: `EdDoc` has the path, the `BareDoc`, the `EdFileInfo`, the
   `EdSyntax`, the language, the load ticket and the view options. Connect `bare_doc_watch` to `edsyntax_edit`,
   `.spans` to `edsyntax_spans`, `.spans_version` to `edsyntax_version`, `.finder` to `EdRegex`.
2. `ui_coder_frame()` runs one time in each frame: take finished loads, call `edsyntax_work` for the visible
   document (4 ms), and call `bare_wake` while work is left.
3. Write the preview editor and the workspace of section 2.7 (tabs, tool row, status line, notices), without the
   folder search panel, the symbol picker and the hex view. Their buttons arrive in step 5.
4. Write the save path in the UI: `UC_CODER_SAVE` calls `edfile_save_lines`, shows the sheets and toasts of
   section 2.9, and announces the result (`bare_announce`).
5. Write the three guards for changes that are not saved (close of a document, close of the window, focus that
   leaves the preview). Use the sheet pattern of `src/ui_rename.c`.
6. Add the command rows and the key routing of section 2.8. Keep the wrap and minimap settings with
   `db_get_bool` and `db_set_bool` (`coder.wrap`, `coder.minimap`).
7. Follow `docs/notes/accessibility.md` for each new control: a role, a label, keyboard reach and a focus ring.

Checks:

- Build and `ctest` pass, with `check_plat` and `test_commands`.
- Make the fixture: `powershell -ExecutionPolicy Bypass -File tools\make_text_fixture.ps1 -LargeMB 0`. Use
  `BARE_EVENTS` to drive the app. Inspect a `BARE_CAPTURE` for: the preview editor on a C file, the workspace
  with three documents, a read-only document, the three sheets; each in Liquid and in Normal, dark and light
  (`CONQUEROR_APPEARANCE`). Inspect one `BARE_RECORD` with real input: select a file, type, Ctrl+S, move the
  focus with changes, open the Editor tab, close a document with changes.
- By hand or by script, in the fixture folder: edit and save a UTF-8 CRLF file with a BOM, then compare the
  bytes outside the edit with the original. The UTF-16, ANSI and mixed files show the read-only text and do not
  save. The binary `.txt` file shows the notice.
- Unsaved changes survive: the focus leaves the preview, a document tab closes with Cancel, the window close
  with Cancel. "Don't save" leaves the file on disk as it was.
- With the focus in an editor, Delete, F2 and Ctrl+Z do not act on files. Check with a file selected.
- The folder checks of the project rules still pass with the preview pane open: an empty folder, a nested folder, a path
  that is not valid, Back and Up.
- Write a `CONQUEROR_FRAMETIMES` log while you type in a 2 MB C file and while you scroll it. Report the median
  and the worst frame. Do not claim a target that the log does not show.

### Step 5. Folder search and replace, symbols, hex view, documents (hard: a folder replace writes many files)

Files: `src/ui_coder_find.c`, `src/ui_hex.c` (new), `src/ui_coder.c`, `src/app.h` (declarations only),
`src/ui_commands.c` (the cases of `UC_CODER_FOLDER`, `UC_CODER_SYMBOL`, `UC_CODER_HEX`), `CMakeLists.txt`
(sources), `docs/notes/code-editor.md` (new), `docs/notes/commands.md`, `README.md`, the work log, the task list.

1. Write the folder search panel, the review sheet and the result sheet (section 2.7, section 2.5).
2. Write the symbol picker and the hex view.
3. Write `docs/notes/code-editor.md`: the limits, the read-only rules, the save sequence, the limits of regular
   expressions, and the list of section 5. Add the `coder` commands to `docs/notes/commands.md` if it lists
   commands. Update the milestone text and the dependency text in `README.md`.
4. Add the work log entry (Changed, Checked, Open) at the top position that the file uses. Set the task to
   `[x]` in the task list. Read both files again immediately before the edit.

Checks:

- Build and `ctest` pass.
- In a disposable copy of the fixture folder: a folder search with a regular expression gives the same match
  count as `rg --pcre2 -c` on the same folder for the files that both read. Replace all with a group, then
  compare each changed file with the expected bytes. A file that you change between the search and the Run
  button is skipped. An open document with changes is skipped and keeps its changes.
- Cancel a search in a large folder (for example the build folder): the worker ends and the app closes cleanly.
- Hex view: the 1 MB-line file and the binary file open. With `-LargeMB 500` the large file opens in less than
  1 second and the window moves to the last offset.
- Captures and one recording of the panel, the review sheet, the picker and the hex view, in both appearances.
- Keyboard only: reach each control of the workspace, the panel and the sheets, and close each with Escape.

## 4. Risks

Data loss:

- A save that damages the original. Control: temporary file in the same folder, flush, `plat_replace_file`,
  never an in-place write, and the failure tests of step 3.
- Bare cannot keep some byte forms (mixed line endings, CR, bad UTF-8, UTF-16). Control: such a document is
  read-only until the "Safe saving" task. The round-trip test covers each form.
- Edits that the user did not save. Control: the three guards of section 2.7. A forced end of the session
  (logoff, power loss, crash) still loses them: there is no recovery file in this step.
- A save over a file that another program changed. Control: the size and time check before each save.
- A folder replace with a wrong pattern. Control: the review sheet, the check of each file against the search
  result, atomic writes, and the outcome list. There is no undo.
- A symbolic link or a hard link that a replace breaks. Control: the final path, and read-only for hard links.
- A file-list key that acts while the user thinks the editor has the focus. Control: the key rule of section 2.7.

Threads:

- `BareDoc`, tree-sitter trees and the UI state belong to the UI thread only.
- The loader and the folder workers share data only through a `PlatLock` and atomic flags. Each `EdRegex`
  belongs to one thread. The app joins each worker before it ends.
- A late result for a ticket that the UI cancelled must be dropped, not shown.

Security:

- File content is not trusted. tree-sitter parsers and their scanners are C code in the app process. Control:
  pinned official releases, the 2 MB limit, the time budget and the match limit. There is no process isolation.
- A pattern from the user can be very slow. Control: the PCRE2 limits and the 250 ms pass limit. JIT is off.
- The mark of the web must survive a save. Control: `ReplaceFileW` and the stream test.
- The folder search must not leave the folder. Control: it follows no reparse point.
- An online-only file must not download without a request. Control: the attribute check before each read.
- Bidirectional control characters in source text are shown as Bare shows them. No warning in this step.

Performance:

- A long line is shaped as one unit. Control: `ED_LINE_MAX`. If a 32 KB line gives a frame above 8 ms, decrease
  the limit and record the value.
- The find bar searches the whole document after each key. Control: the 16 MB limit and the pass limit.

Concurrent sessions:

- `CMakeLists.txt`, `THIRD_PARTIES.md`, `cmake/packaging.cmake`, `src/ui_commands.c`, `src/ui_commands.h`,
  `src/app.h`, `src/main.c`, `src/plat/plat_file.h`, `src/plat/win/file.c`, the work log and the task list change in
  other sessions (on 2026-12-17 the work tree had changes in the two `plat` files). Make one small edit at a time.
- Before you add `plat_replace_file`, search `src/plat/` for a function that already calls `ReplaceFileW`. If
  another session added one, use it and do not add a second one.
- If the build fails in a file that the step does not name, wait one minute and build again, five times at most.
  Then report it. Do not repair that file.

## 5. Not in this task

- Editable UTF-16, ANSI and mixed line endings; the crash test of the save; external-change reload and compare;
  the large-file mode ("Safe saving").
- Remote and peer files (their backends do not exist). Save as, and a new file from the editor.
- The Editor tab in a window of its own, and the open documents in the saved session.
- A match across line breaks. Highlighting inside Markdown code fences. A PowerShell grammar.
- Multiple cursors from commands, folding, LSP (the specification says "later").
- A full UI Automation text pattern for the editor. An undo for a folder replace. Recovery files.
- A preview pane that the user can resize.

## 6. Parts that need the owner

- A Narrator run over the preview editor, the Editor tab, the sheets and the folder search panel.
- An installer run on a clean machine, to confirm the new license files and that the editor starts.
- A review of the syntax colours on the owner's display, in Liquid over a busy desktop.
