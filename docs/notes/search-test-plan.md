# Milestone 2 search test plan

Source: `PRODUCT_SPEC.md`, “Search” and “Performance and release acceptance”. This is a release plan for the indexed service, per-user fallback and on-demand content search. Record the pinned goz and ripgrep versions and the actual query syntax used by the shipped UI; the examples below describe query intent rather than prescribing parser tokens.

## Test setup and evidence

- Use disposable roots under `%TEMP%` and a dedicated Windows test account. Never point destructive fixture steps at personal folders. Build a manifest before each run with volume identity, file identity where available, full path, name, readable status, size, modification time and content marker. Compare visible paths and counts with the manifest after the index settles; compare only within the selected scope and current account's permitted view.
- Create a one-million-name NTFS fixture on the reference SSD for latency. Seed controlled exact names, shared prefixes, quoted phrases, extensions, dates, sizes, paths, exclusions and no-match strings. Include hard links, nested folders, Cyrillic/CJK/emoji names, case variants, inaccessible folders and a name with a wildcard character. Keep a smaller removable exFAT fixture and a network-share fixture for fallback and reconnect checks. Give two removable volumes different identities but the same drive letter in successive runs.
- Run on a documented Windows 11 x64 PC with local SSD, 16 GB RAM and hardware GPU acceleration. Record CPU/GPU, power mode, display scale, index size and name count, index age, cold/warm state, service mode, selected roots, account permissions and shipped dependency versions. Keep cold and warm timing tables separate. Time from the keystroke event to the first visible result page, not merely the backend reply. Capture correctness, first-page count, total count when available, skipped/incomplete status, p50/p95/max and per-query failures. Collect at least one run in each appearance.
- Wait for a declared ready/settled index before warm measurements. Cold runs start from a documented service/app/cache state. Repeat the 100-query suite enough times to obtain a stable p95; retain raw per-query samples and report the sample count. Do not claim the 50 ms target from a fixed-clock recording. Measure live frame intervals separately if checking UI responsiveness.

## Functional checks

### Scope, parsing and results

- [ ] Ctrl+F searches the active folder and descendants; Ctrl+Shift+F searches only configured global locations. The scope remains visible while typing and in results, including after changing tabs or panes. Filename and path results appear as typing proceeds.
- [ ] Exercise quoted phrases, extension/date/size filters, exclusions, wildcard and explicit regex, including invalid regex and contradictory filters. Confirm examples in the search menu match the shipped syntax. Check Unicode names and paths, case handling, hard links as distinct paths, nested paths, broad matches and zero matches against the manifest.
- [ ] Exact names and prefixes rank first by default; ties are deterministic across repeat queries and pages. Explicit sort is applied to the full match set before paging. First page contains no more than 100 rows; later pages have no gaps or duplicates and the union agrees with the manifest.
- [ ] Rapidly replace query A with B, then C while A is slow and while additional pages are pending. Only C's replies may change the visible results, count, selection or status. Cancel or close the tab during a query and check that work stops and the UI remains responsive.
- [ ] Enter opens the selected result. Open containing folder navigates there and restores selection to the same file identity. A stale or removed result reports that it is unavailable without opening another file at the same path.

### Change reconciliation

For each row below, query both the old and new name/path and compare paths and counts with a fresh manifest after the provider reports settled. Repeat with the app open and after restart. Keep identities and modification times in the evidence.

| Change in disposable fixture | Expected result |
| --- | --- |
| Create file and nested directory | New paths become searchable once, under the correct scope. |
| Rename file or parent directory | Old paths disappear; new paths appear once; no stale descendants. |
| Move within a volume and across selected roots | Old path disappears and destination appears only when its root is in scope. |
| Move across volumes | Destination appears after successful copy; source remains searchable until the move succeeds, then disappears. |
| Delete one file and a directory tree | Deleted paths and descendants disappear; counts reconcile. |
| Lose NTFS journal history, then rebuild | Results are marked incomplete while recovery runs; settled results equal a clean enumeration. No stale result is presented as complete. |
| Unmount and remount the same disk | Offline results are labeled offline; on reconnect changes reconcile against the same volume identity. |
| Mount a different disk at the old drive letter | Old results are never attributed to the new disk; new disk results follow its own identity. |

### Permissions, service and content

- [ ] With whole-volume indexing unselected, only chosen readable roots are indexed. The app runs as the current user. On a shared PC, test two ordinary accounts: names, paths, counts and suggestions from inaccessible content do not leak across accounts, including when an elevated service has indexed the volume. Whole-volume mode requires explicit opt-in and the setup discloses its scope.
- [ ] Pause, rebuild and remove-index controls update status and results coherently. Simulate disabled service, no-admin installation, exFAT USB and network share; background enumeration under the user token works for selected roots, with per-user persisted index and reconnect reconciliation. Inaccessible roots and unsupported content are reported as skipped, not as silent zero matches.
- [ ] On-demand ripgrep content search honors folder/global scope, exclusions and hidden-file preference. Verify a readable match and snippet, no match, binary/unsupported file, denied file, and cancellation. Confirm content search does not begin merely because a filename query is typed. A cloud placeholder asks consent before any download; refusal leaves the placeholder undownloaded and reports the skip.
- [ ] Disconnect a network root during search, then reconnect; preserve other results, label partial/offline state, and reconcile later. Search in an empty root, with an invalid root, and with all roots unavailable; each state has a recovery action.

## 100-query latency and correctness suite

Run the following ten groups of ten query intents against the million-name fixture. For filter rows, render each intent using the actual shipped syntax, save the exact submitted text, and check the expected manifest set. Seed fixture names so every positive intent has matches; the broad group should include results well beyond one page. Vary query order between repetitions to avoid measuring only a warmed first group.

| IDs | Ten representative query intents |
| --- | --- |
| 01–10, broad terms | `a`, `e`, `report`, `image`, `video`, `project`, `backup`, `draft`, `2026`, `final` |
| 11–20, exact names | `invoice-001.pdf`, `invoice-500.pdf`, `clip-001.mp4`, `clip-500.mp4`, `notes.txt`, `README.md`, `预算表.xlsx`, `отчёт.txt`, `🌟-cover.png`, `file 10.txt` |
| 21–30, prefixes | `invoice-0`, `invoice-5`, `clip-0`, `clip-5`, `proj-a`, `proj-z`, `backup-2`, `draft-q`, `frame-00`, `render-9` |
| 31–40, path terms | `assets/`, `assets/icons`, `src/`, `src/ui`, `media/`, `media/raw`, `archive/`, `archive/2026`, `客户/`, `сцены/` (use Windows separators in submitted queries) |
| 41–50, quoted phrases | `"annual report"`, `"final cut"`, `"project plan"`, `"meeting notes"`, `"raw footage"`, `"client review"`, `"budget draft"`, `"release candidate"`, `"scene one"`, `"file 10"` |
| 51–60, extensions | `.txt`, `.pdf`, `.png`, `.jpg`, `.mp4`, `.mov`, `.md`, `.xlsx`, `.zip`, `.json` |
| 61–70, date/size filters | modified today, modified yesterday, modified this week, modified last month, modified before fixture cutoff, size zero, size under 1 KiB, size 1–10 MiB, size over 1 GiB, `.mp4` over 100 MiB |
| 71–80, exclusion and combinations | report excluding draft, image excluding thumbnail, video excluding raw, project excluding archive, `.pdf` excluding invoice, `assets/` excluding icons, modified this week excluding backup, `.mp4` over 100 MiB excluding proxy, `"final cut"` excluding old, `README.md` excluding vendor |
| 81–90, wildcard/regex | `invoice-*.pdf`, `clip-???.mp4`, `frame-*.png`, `backup-202?.zip`, `proj-?.json`, regex `^invoice-[0-9]{3}\.pdf$`, regex `^clip-[0-9]+\.mp4$`, regex `^render-(a|b)`, regex `\.md$`, regex `^file (2|10)\.txt$` |
| 91–100, no matches | `zz-no-such-file-001` through `zz-no-such-file-010` (ten distinct queries) |

Pass the milestone search gate when all correctness, permission and recovery checks pass and warm filename search p95 is **under 50 ms** from keystroke to first visible page across this suite. Report misses and broad-query timings individually. Record cold results without applying the warm threshold. The wider release measurements for 100,000-entry browsing, 60 Hz frames, startup/idle and media recovery have separate targets in the spec; they are not established by this search suite.

## Coverage against current search (no index yet)

Checked against `README.md` ("Search (milestone 2, in progress)"), `src/query.c`, `src/fs.c`, and `src/tabs.c`. Currently, BareSplorer ships an unindexed breadth-first walker (`fs_search`) for `Ctrl+F` in the active folder and its subfolders, while `goz`, `ripgrep`, `Ctrl+Shift+F`, the query-examples menu, and restoring searches on `Back` are not built yet.

### Testable now (with current `fs_search` + `query.c`)

- **Local folder + descendant search (`Ctrl+F`)**:
  - Searching as you type (120 ms debounce), keeping the scope visible (`"N results in <folder> and its subfolders"`), and reporting skipped unreadable subfolders.
  - Skipping junctions/reparse points and hiding hidden items unless *Hidden items* is enabled.
  - Superseding queries (A -> B -> C), cancelling on `Esc` or tab close, and `Enter` (open) / `Ctrl+Enter` (open containing folder with item selected).
  - Empty root, invalid/missing root, and denied subfolder counts.
- **Query syntax and ranking (`src/query.c`)**:
  - Words (all must match, case-insensitive), `"quoted phrases"` (quotes also disable `*`/`?` wildcards), `-exclusions`, `*` and `?` wildcards, path terms (`src\ui` or `src/ui`), `ext:jpg;png` (or `,`), `size:` (`empty`..`huge`, comparisons, `A..B`), `date:` / `modified:` / `dm:` (`today`, `yesterday`, `week`, `month`, `year`, `YYYY`, `YYYY-MM`, `YYYY-MM-DD`, comparisons, `A..B`), `folder:` / `file:` / `kind:`, and `regex:` / `re:` (supporting `.`, `[]`, `[^]`, `\d \w \s`, `*`, `+`, `?`, `^`, `$`, `|`).
  - Syntax error reporting (invalid `regex:`, `size:`, `date:`, `ext:`, `kind:`).
  - Default relevance ranking (exact name, prefix, word start, substring, deterministic ties) and explicit column sorting (`Name`, `Date`, `Folder`, `Size`) across all matches.
  - Note: results from `fs_search` are capped at `FS_SEARCH_MAX` (250,000) rather than paged in 100-row `goz` pages, and `test_search` / `bench_fs` already exercise live disk walks against disposable fixtures.

### Waiting for `goz` (indexed search, service, fallback)

- **Global search & scale**: `Ctrl+Shift+F` across configured locations, 100-row result paging (`goz` adapter), and the `< 50 ms` warm latency gate across 1,000,000 indexed names (current unindexed `fs_search` walks 100,000 files in 128–182 ms warm).
- **Change reconciliation & persistence**: all persistent-index rows in the *Change reconciliation* table (especially NTFS journal loss + rebuild with incomplete status, unmount/remount offline labels, drive-letter reuse with a different volume identity, and restart recovery). Currently `fs_search` has no persisted index and walks live disk state per query.
- **Service, permissions & fallback**: whole-volume opt-in, elevated service cross-account permission isolation, pause/rebuild/remove-index controls, and the per-user SQLite fallback index for disabled service / non-admin / exFAT USB / network shares (including disconnect/reconnect recovery).

### Waiting for `ripgrep` (content search)

- On-demand text content search (`rg.exe`), matching line snippets, hit counts, no-match/binary/unsupported handling, denied-file reporting, confirming content search does not start on filename typing, and cloud-placeholder consent before downloading online-only files.

### Waiting for remaining Milestone 2 UI work

- Query examples in the search menu (and verifying those examples match `query.c`).
- Keeping an active search when navigating `Back` to it.
- Explicit stale/removed-result feedback if an item is deleted between appearing in results and opening.
- Regex groups `( )` if `query.c` adds them later (currently refused as unsupported).

### 100-query suite readiness (syntax mapping)

| IDs | Status now | Shipped syntax / caveat |
| --- | --- | --- |
| 01–10 (broad) | Run now (functional) | No 100-row paging yet; capped at 250,000 matches; `< 50 ms` 1M-name target waits for `goz`. |
| 11–20 (exact) | Testable now | Quote multi-word exact names like `"file 10.txt"` so spaces aren't split into separate terms. |
| 21–30 (prefixes) | Testable now | Supported directly (`invoice-0`, etc.). |
| 31–40 (path terms) | Testable now | Both `\` and `/` work (`query.c` normalizes `/` to `\`). |
| 41–50 (phrases) | Testable now | Supported directly (`"annual report"`, etc.). |
| 51–60 (extensions) | Testable now | Render as `ext:txt`, `ext:pdf`, etc. (bare `.txt` is a substring match, not extension-only). |
| 61–70 (date/size) | Testable now | `date:today`, `date:yesterday`, `date:week`, `date:<YYYY-MM-DD`, `size:empty`, `size:<1kb`, `size:1mb..10mb`, `size:>1gb`, `ext:mp4 size:>100mb`. Note: `date:month` is rolling 30 days; use `date:YYYY-MM` for a specific calendar month. |
| 71–80 (exclusions) | Testable now | Prefix exclusions with `-` (for example `report -draft`, `ext:mp4 size:>100mb -proxy`). |
| 81–85 (wildcards) | Testable now | Supported directly (`invoice-*.pdf`, `clip-???.mp4`, etc.). |
| 86–90 (regex) | Partial | Use `regex:`. Groups `(...)` and `{n}` quantifiers are not supported in `query.c`: rewrite 86 as `regex:^invoice-\d\d\d\.pdf$`; 87 and 89 work as-is (`regex:^clip-[0-9]+\.mp4$`, `regex:\.md$`); 88 (`^render-(a\|b)`) and 90 (`^file (2\|10)\.txt$`) fail until groups exist unless rewritten with top-level `\|` (`regex:^render-a\|^render-b`, `regex:^file 2\.txt$\|^file 10\.txt$`). |
| 91–100 (no matches) | Testable now | Supported directly. |
