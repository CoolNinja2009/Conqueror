# ripgrep integration note

Reference for integrating `rg.exe` as BareSplorer's on-demand text content search backend (`src/search.c`). Checked against `ripgrep 15.2.0` (`+pcre2`) on Windows 11 x64.

## Process launch and isolation

Launch `rg.exe` directly via Win32 `CreateProcessW` (never through `cmd.exe`), passing wide UTF-16 arguments so paths with spaces, quotes, `&`, or non-Latin characters need no shell escaping.

Recommended baseline flags:

- `--no-config`: prevents `RIPGREP_CONFIG_PATH` or user config files from injecting unexpected defaults.
- `--json`: streams JSON Lines (`begin`, `match`, `context`, `end`, `summary`) on stdout.
- `-e <pattern>` (or `--` before the pattern): prevents patterns starting with `-` from being parsed as flags.
- `--` before `<root_path>`: separates options from the target directory path.
- `CREATE_NO_WINDOW`: prevents a console window flash when launching from the GUI.
- Redirect `stdin` to `NUL` (or an immediately closed handle) so `rg` never blocks waiting on standard input if arguments are malformed.
- Redirect `stdout` (JSON Lines) and `stderr` (fatal CLI/regex syntax errors) to anonymous pipes. Close the parent's copies of the child write-end handles immediately after `CreateProcessW` returns so `ReadFile` sees EOF (`ERROR_BROKEN_PIPE`) as soon as `rg` exits or is terminated.

Exit codes:

- `0`: one or more matches found.
- `1`: search completed with zero matches.
- `2`: error (for example, invalid regex syntax or inaccessible root path; details are on `stderr`).

## Flags for JSON output (`--json`)

`--json` outputs one UTF-8 JSON object per line on stdout with five message `type` values: `begin`, `match`, `context`, `end`, and `summary`.

Important behaviors verified on `ripgrep 15.2.0`:

- `--json` implicitly and unconditionally enables `--stats` (populating `stats` in `end` and `summary`) and `--no-messages` (suppressing per-file open/read errors on `stderr`).
- Standard formatting flags such as `-o`/`--only-matching`, `--heading`, `-r`/`--replace`, and `-M`/`--max-columns` **have no effect** when `--json` is set. Truncate long lines or extract snippets in C when formatting results for the UI.
- Flags that *do* bound work and work alongside `--json`:
  - `-m <NUM>` / `--max-count=<NUM>`: cap matching lines per file.
  - `--max-filesize=<NUM>[K|M|G]`: skip very large files (for example `--max-filesize=50M`).
  - `-j <NUM>` / `--threads=<NUM>`: cap worker threads if needed to avoid memory spikes or keep CPU headroom.
  - `-n` / `--line-number`: redundant under `--json` (line numbers are always included in `match` objects), though harmless.
- Pattern mode flags:
  - `-F` / `--fixed-strings`: literal text search (recommended default for plain text queries).
  - `-i` / `--ignore-case`, `-s` / `--case-sensitive`, `-S` / `--smart-case`: case sensitivity.
  - `-P` / `--pcre2` or `--engine=auto`: enables look-around / backreferences when explicit regex mode is active.

### Sample `rg --json` output

Captured from `rg --json -n "SQLite" PRODUCT_SPEC.md` (`ripgrep 15.2.0`):

```json
{"type":"match","data":{"path":{"text":"PRODUCT_SPEC.md"},"lines":{"text":"| Persistent state | SQLite amalgamation for settings, tabs, favorites, fallback index, transfer outcomes and watch history. Use schema migrations, transactions and a single write queue. [SQLite](https://sqlite.org/) |\n"},"line_number":125,"absolute_offset":24488,"submatches":[{"match":{"text":"SQLite"},"start":21,"end":27},{"match":{"text":"SQLite"},"start":188,"end":194}]}}
```

Note on offsets and keys:

- `submatches[].start` and `end` are **byte offsets** into `lines` (0-based), and `absolute_offset` is the byte offset of the line from the start of the decoded stream.
- On Windows, `path.text` uses `\` separators by default (`--path-separator=/` can override if ever needed).

## Cancellation by killing the process

When the user edits the query, switches tabs, closes search, or clicks Cancel:

1. Bump the search generation counter in `src/search.c` so any already-parsed results from the old run are discarded before reaching the UI.
2. Assign the child process to a Win32 Job Object (`CreateJobObjectW` + `SetInformationJobObject` with `JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE`) at launch, or call `TerminateProcess(hProcess, 1)` directly on cancel (Job Object also guarantees cleanup if BareSplorer exits or crashes).
3. Wait briefly (`WaitForSingleObject`) on the process/reader thread to drain or see `ERROR_BROKEN_PIPE` from `ReadFile` on stdout, then close `hProcess`, `hThread`, and the pipe read handles.
4. Keep the JSON line reader buffer bounded per line (a file with a single huge minified line can produce a multi-megabyte `match` JSON line); if a line exceeds the snippet buffer, skip/truncate safely rather than blocking or OOM-ing.

Note: do not rely on closing stdout alone to make `rg` exit promptly during a directory walk with no matches — `rg` will keep scanning until it attempts to write. Always terminate the process/job explicitly.

## Encoding handling

- **Default (`--encoding=auto`)**: `rg` checks each file for a UTF-8 or UTF-16 (LE/BE) byte-order mark (BOM). When a UTF-16 BOM is present, `rg` transcodes the stream to UTF-8 for matching and emits valid JSON `"text"` strings.
- **Files without a BOM or non-UTF-8 bytes**: `rg` performs no heuristic charset guessing without a BOM; it searches raw bytes. If a matched line (or path) contains invalid UTF-8 bytes, `--json` emits `"bytes"` with **Base64-encoded raw bytes** instead of `"text"`:

  ```json
  {"type":"match","data":{"path":{"text":"...\\latin1.txt"},"lines":{"bytes":"aGVsbG8g/yBCYXJlCg=="},"line_number":1,"absolute_offset":0,"submatches":[{"match":{"text":"Bare"},"start":8,"end":12}]}}
  ```

  `src/search.c` must accept both `"text"` and `"bytes"` on `path`, `lines`, and `submatches[].match` objects. For `"bytes"` in `lines`, Base64-decode and sanitize invalid sequences (for example replacing invalid bytes with `U+FFFD` or converting via `CP_ACP` if configured) before passing UTF-8 to Bare.
- **Explicit encoding**: pass `-E <ENCODING>` / `--encoding=<ENCODING>` (WHATWG Encoding Standard labels, such as `windows-1252` or `utf-16le`) when the user selects a specific encoding, `--encoding=none` to search raw bytes including BOMs, or `--no-encoding` to revert to `auto`.
- **Binary files and BOM-less UTF-16**: by default `rg` stops reading a file at the first NUL (`0x00`) byte. That skips binaries cleanly, but also skips BOM-less UTF-16 files unless `-E utf-16le` is specified. Do not pass `-a`/`--text` by default (it searches binary files as text).
- **Line endings**: `--crlf` treats `\r\n` as the line terminator so regex `$` anchors match before `\r\n` on Windows text files.

## Limiting to one folder tree

- **Single root**: pass the active folder as the single `PATH` argument after `--` (`rg --json --no-config -e <pattern> -- <folder>`).
  - Keep paths in canonical Win32 form; if passing a `\\?\` extended-length path when `MAX_PATH` is exceeded, strip `\\?\` (or `\\?\UNC\`) when displaying/matching against BareSplorer's normal paths if `rg` echoes the prefix back in `path.text`.
- **Depth limit**:
  - Omit `--max-depth` for `Ctrl+F` ("current folder and descendants").
  - Pass `--max-depth=1` (`-d 1`) if searching only direct children of the folder.
- **Symlinks, junctions, and mount points**:
  - Symlinks/junctions are **not** followed by default (`-L` / `--follow` is off), preventing directory cycles and escaping the target folder tree.
  - Pass `--one-file-system` if traversal should not cross into mounted sub-volumes or reparse-point mount targets inside the tree.
- **Hidden items and ignore files** (per `PRODUCT_SPEC.md` scope/exclusions/hidden preferences):
  - Hidden files/folders (`.`-prefixed or Windows `FILE_ATTRIBUTE_HIDDEN`) are skipped by default; pass `--hidden` (`-.`) when BareSplorer's hidden-items preference is enabled. Note that `--hidden` also enters `.git` unless excluded with `-g '!.git/'`.
  - `.gitignore`, `.ignore`, and `.rgignore` are respected by default; pass `--no-ignore` when the user disables ignore-file filtering for general file-manager search.
  - User exclusions and extension filters map to `-g` / `--glob` (e.g. `-g '*.txt'`, `-g '!build/'`). Later `-g` flags override earlier ones.
- **Inaccessible files and cloud placeholders**:
  - `rg` silently skips unreadable files under `--json` (implied `--no-messages`); BareSplorer cannot get a per-file "skipped" list directly from `rg --json` stderr. If reporting skipped/inaccessible/unsupported counts or enforcing cloud-placeholder consent (`FILE_ATTRIBUTE_OFFLINE` / `FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS`), pre-walk or filter candidate files via Win32 metadata (or pass `-g '!<relative_path>'` / explicit file list) so `rg` does not trigger cloud-file hydration without user consent.
