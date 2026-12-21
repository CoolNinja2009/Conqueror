# Milestone 19: the context engine

Status: phase 0 is complete. Phase 1 (the context profiler) is in work. Date: 2026-12-21.

Source of the task: the owner's research brief "Agent Context Optimization" (December 2026).
Related note: `docs/notes/context-prior-art.md` (prior art and the novelty matrix).

## 1. Intent

AI agents that write software use many tokens to find things that the files, the compiler, Git and
earlier sessions know already. The context engine is a local program that measures this cost, finds its
causes and removes the causes that are safe to remove.

The target is the **cost of each task that is complete and verified**. A smaller token count is not the
target. Two papers of 2026 show that a token cut can make the bill larger (see the prior-art note).

## 2. Goals, non-goals and failures

Goals:

1. Measure first. No reduction is built before the profiler shows that its cause is large.
2. Give a headless program with a command line. It must be useful without the Conqueror window.
3. Use only the supported interfaces of Claude Code: hooks, MCP, OpenTelemetry and settings files.
4. Keep the original source as the only authority. Each fact from the engine has a source span and a version.
5. Report negative results. A reduction that does not pay is removed or stays off.

Non-goals:

- A vector database, a general RAG wrapper or a new file system server for agents.
- A change to the closed model, its cache or its account data.
- Work on open-weight neural methods (section 13 of the brief). This stays a separate, optional track.

Failures (the work is a failure if one of these is true, even when the token count is lower):

- The engine hides a failed test, a warning or exact source from the agent.
- The engine costs more tokens than it removes (tool definitions, hook messages, extra calls).
- A number in a report looks measured but is a guess.

## 3. What phase 0 found

### 3.1 The repository

| Part | Lines (physical, counted 2026-12-21) |
|---|---|
| `src/` C and headers | 115,714 (plus 555 lines of C++) |
| `tests/` C | 26,612 |
| `remote/src` Rust | 13,100 |
| Shaders and tools | 2,346 |
| Total in this repository | about 158,300 |
| `..\Ravager` (Go) and `..\Bare` (C) | 57,114 and 81,483 |

The brief says about 180k lines. This repository has about 158k. With Ravager it has about 215k.

Parts that the engine can use again:

| Need | Existing part | Limit |
|---|---|---|
| Change watch | `plat_watch_items_start` (`src/plat/plat_watch.h`) with an overflow result | Windows only, C only |
| Symbols | `ed/edsyntax.c`, tree-sitter for 10 languages (no Go) | Needs an editor document, one thread, definitions only |
| Git | `git_exec` (`src/git.h`), a `git.exe` child process | Synchronous C API |
| Path index | `catalog.c`, its own SQLite file | Paths only, a full scan for each change |
| Saved state | SQLite 3.54.1 through `db.c` | FTS5 is not enabled. One writer thread |
| Helper process | `cmake/remote.cmake` (Rust) and `cmake/ravager.cmake` (Go) | None |
| Agent or token code | None exists | - |

### 3.2 The interfaces of Claude Code (official documents, read 2026-12-21)

- **Hooks.** 35 events. `PreToolUse` can replace the tool input (`updatedInput`). `PostToolUse` can
  replace the result that the model sees (`updatedToolOutput`, same shape as the tool output). The
  documents do not give the first version for this field. A hook message is cut at 10,000 characters.
  `PreCompact`, `PostCompact`, `SessionStart` (with `source`), `SubagentStart` and `SubagentStop` exist.
- **OpenTelemetry.** The `claude_code.api_request` event has `input_tokens`, `output_tokens`,
  `cache_read_tokens`, `cache_creation_tokens`, the 5-minute and 1-hour write split, `cost_usd`,
  `duration_ms`, `ttft_ms` and `request_id`. The `tool_result` event has `tool_result_size_bytes`.
  Prompt text is off by default. A file exporter is not documented.
- **MCP.** Tool definitions are deferred by default. A result is limited to 25,000 tokens
  (`MAX_MCP_OUTPUT_TOKENS`). A plugin can hold hooks and an MCP server together.
- **Session transcripts.** The documents call the format internal and say that it can change in each
  release. We read it for the baseline only, behind a version check.
- **Prices.** A 5-minute cache write costs 1.25x of the input price and a 1-hour write costs 2x. A cache
  read costs 0.1x, but 0.05x on Opus 5.5 and Sonnet 5.5 and 0.025x on Fable. The three input fields
  (`input_tokens`, `cache_creation_input_tokens`, `cache_read_input_tokens`) are disjoint.
- **Not in Claude Code.** Context editing (`clear_tool_uses`) and the memory tool are API features. A
  policy that needs them runs only in an experimental runtime, and its results are not claimed for Claude Code.

### 3.3 What is observable

| Quantity | Class | Source |
|---|---|---|
| Tokens of each API call, by price class | Measured | `usage` in the transcript, or the OpenTelemetry event |
| Thinking tokens | Measured where the field is present | `usage.output_tokens_details.thinking_tokens` |
| Compaction, with tokens before and after | Measured | `compact_boundary` records, `PreCompact` and `PostCompact` hooks |
| Bytes of each tool result | Measured | Transcript, hooks, OpenTelemetry |
| Tokens of one tool result | Estimated | Calibration from usage deltas (section 6.4) |
| Original output before another hook changed the command | Unavailable | rtk changes the command before it runs |
| What is in the active context of the model | Unavailable | We infer it from compaction marks only |
| Size of the system prompt and the tool definitions | Reconstructed | Input size of the first call of a thread |
| Cause of a cache miss | Reconstructed | Time gap, model change, compaction mark |
| Use of the subscription allowance | Unavailable | No conversion from tokens is documented |
| Bill | Unavailable | We report a list-price estimate and name it so |

### 3.4 The local traces (scan of 2026-12-21, keys and counts only)

- 199 transcript files, 1.17 GB, 54 sessions, Claude Code 2.1.345 to 2.1.353.
- One API response is written as several lines, one for each content block. All lines of one
  `message.id` hold the same `usage`. A sum without removal of duplicates is about 2.5x too large.
- 1,261 `message.id` values are in more than one file (a subagent file repeats lines of its parent).
- Totals without duplicates: 14,372 API calls. Input 29,314 tokens, cache writes 51.7 million, cache
  reads 2,826 million, output 14.3 million. Subagents made 43% of the calls.
- Tool results by bytes: Read 330 MB (2,581 calls, part of it images), Bash 23 MB (11,812 calls).
- One hook is installed: rtk on `PreToolUse` for Bash. Telemetry is off.

These totals were known before section 7 was written. Section 7 says which hypotheses they touch.

## 4. Approaches

| Approach | For | Against |
|---|---|---|
| A. C code in `splorer_core` and a C helper | One language, direct use of `edsyntax` and `git_exec` | JSON has no writer, SQLite has no FTS5, text from logs and sources is untrusted input for C parsers, MCP in C is much new code |
| B. A new Rust crate `context/`, built as `ConquerorContext.exe` | Safe parsers, `serde_json` is in use already, the build pattern of `remote/` exists, no change to the C core | A second Rust crate to keep. Tree-sitter grammars are linked a second time |
| C. Go code in Ravager | Go is fast to write | Ravager is a different repository with a different job |
| D. A script plugin for Claude Code only | Smallest work | Not headless for other agents, a runtime to install, not native |

Decision: **B**. The engine is not part of `ConquerorRemote.exe`, because that process has sockets and
the engine must have none. The engine links no network crate. Conqueror starts it as a helper process,
as it does for the other helpers.

Trace source for phase 1: the session transcripts. They exist already, so the baseline costs nothing.
The hooks and the OpenTelemetry events are the stable sources and come in phase 2.

## 5. Architecture

```
ConquerorContext.exe  (Rust, no sockets)
  profile   read traces, compute metrics, find causes           phase 1
  hook      log sizes in monitor mode; later replace results     phase 2
  index     symbols, spans and digests in its own SQLite file    phase 2 and 3
  expand    exact source for a handle, with a version check      phase 2
  mcp       stdio server with at most four tools                 phase 2
  integrate install and remove, with a backup of the settings    phase 2 and 5
Conqueror.exe  shows status, reports and the policy switch        phase 5
```

Rules for all phases:

- Each policy has its own switch. The modes are: off, profiler only, conservative, experimental.
- In profiler mode the engine changes no tool call and no result.
- A failure of the engine gives the unchanged result. It never gives an empty result.
- Each number in a report has a class: `measured`, `reconstructed`, `estimated` or `unavailable`.
- The engine stores no prompt text and no file content by default. It stores sizes, hashes and spans.

A source handle (phase 2) has this form: `cq://<repository id>@<digest>/<path>#<symbol>:L<a>-L<b>`.
The digest is the content hash of the file. `expand` refuses a handle whose digest is not current and
returns the current source with a note. This is a deterministic guarantee. Retrieval quality is not.

## 6. Phase 1: the context profiler

### 6.1 Command line

```
ConquerorContext profile <path>... [--json <file>] [--redact] [--top <n>] [--prices <file>]
ConquerorContext version
```

A path is a transcript file, a session folder or a project folder (searched for `*.jsonl` in all
subfolders). The command prints a text summary. `--json` also writes the full report. `--redact`
replaces each path with a short hash and its file extension. The command writes no other file.

### 6.2 Rules for the reader

1. Read line by line. Do not load a file fully into memory.
2. Count each `message.id` one time, across all files. Read the top-level session files first, so that
   a repeated call belongs to its first owner.
3. A thread is one session (the main thread) or one subagent of a session (`agentId`, or the file name).
4. When `usage.iterations` is a list with items, the billed tokens are the sum of the items. The
   context size is from the top-level fields. Count how many calls have this difference.
5. Count a record of an unknown `type` by type and bytes. Do not guess its meaning.
6. Record each `version` value. Print a warning for a version outside 2.1.345 to 2.1.353.
7. For a tool result, keep the tool name, the text bytes, the number of image parts, the error flag and
   a 64-bit hash of the text. Do not keep the text.
8. For Read, take the path and the range from the tool input, and the delivered range from
   `toolUseResult.file` when it is present. For Edit and Write, take the path. For Bash, take
   `bashEditDiff.changedFiles` as changed paths.

### 6.3 Metrics

- Tokens by price class, by model, by session, and for the main thread and the subagents. Measured.
- List-price estimate by price class. Estimated. The price table is a data file with a date and a
  source address. A model that is not in the table has no cost, and the report says so.
- Context size of each call: `input_tokens + cache_read_input_tokens + cache_creation_input_tokens`.
  The report gives the median, the 90th percentile and the maximum for each thread. Measured.
- Processing ratio of a thread: the sum of the context sizes of all calls, divided by the sum of the
  cache writes and the uncached input. It shows how often an introduced token is processed again. A
  high value is not proof of waste. Reconstructed.
- Thread prefix: the context size of the first call of a thread. It contains the system prompt, the tool
  definitions, the instructions and the first message. Reconstructed.

### 6.4 Token calibration from usage deltas

Between two calls of one thread, the context grows by the output of the first call and by the new
content. The official fields give this growth. The reader knows the bytes of the new tool results.

1. Take the intervals with tool results only: no user text, no attachment, no image, no compaction, the same model.
2. Compute `delta = context(i+1) - context(i) - output_tokens(i)`. Keep intervals with `delta > 0`.
3. Fit `delta = a * bytes + b * results` for each model, with least squares.
4. Fit on the sessions with an even index and test on the others. Report the median relative error.

`a` is the tokens for each byte. `b` is the wrapper cost of one result. All token counts of single items
are `estimated`, with the error of the test set next to them.

### 6.5 Carry attribution

An item that enters the context is processed again in each later call until a compaction or the end of
the thread. For each source (tool name, assistant output, thread prefix) the profiler computes:

- introduced tokens (estimated for tool results, measured for output and prefix),
- carried token-calls: the tokens multiplied by the number of later calls in the same segment,
- estimated carry cost: the carried tokens at the cache read price of each later call.

Then it compares the sum of all carried tokens with the measured cache reads of the thread. The report
gives this ratio. This check shows how much of the measured cache traffic the model explains.

### 6.6 Detectors

| Detector | Rule | Class of the brief |
|---|---|---|
| `duplicate_read` | Same path and same content hash two times in one segment of one thread | Redundant reads |
| `reread_after_compaction` | As above, with a compaction between the two reads | Context thrashing |
| `overlapping_read` | Same path, the line ranges overlap, the content is not the same | Overlapping reads |
| `cross_thread_read` | Same path and hash in two threads of one session | Agent duplication |
| `cross_session_read` | Same path read in three or more sessions | Repeated discovery |
| `large_result` | Text of one result above 20,000 bytes, by tool | Read and log amplification |
| `retry_loop` | Same tool and same input hash two or more times in sequence, each with an error | Retry amplification |
| `edit_failure` | An Edit or Write result with the error flag | Stale context |
| `cache_rewrite` | Cache read below 50% of the previous context size and cache write above 20%, with no compaction between. Cause: time gap above the cache lifetime, model change, or unknown | Cache churn |
| `single_tool_run` | Three or more calls in sequence that each hold one read-only tool call | Tool amplification |

Each finding has a count, estimated tokens, and references to the evidence (call IDs, tool call IDs, paths).

### 6.7 Report

The JSON report has `schema_version: 1`. Each metric is an object with `value` and `class`. The text
summary has at most 80 lines: totals, cost by price class, carry by source, and the detectors by size.

### 6.8 Tests

Each reader rule and each detector has a unit test with a trace that the test code makes. One test
checks the removal of duplicates across two files. One test checks that a report holds no content text.

## 7. Baseline experiment and hypotheses

The baseline is the 54 existing sessions on this repository. It costs no API money. It is an
observation of one user, one repository and mostly one model, with rtk active. It has no success
labels, so it cannot give the cost of a solved task. It can show where the tokens go.

The hypotheses were fixed on 2026-12-21, before the first profiler run. The four totals of section 3.4
were known at that time. They touch H1 only.

| ID | Hypothesis | If it is false |
|---|---|---|
| H1 | Cache reads are more than 40% of the estimated list cost | Control of new content and of output comes before work on context size |
| H2 | Read results are 40% or more of the estimated tokens of all text tool results | Build the reduction of command output before symbol retrieval |
| H3 | Exact duplicate reads in one segment are 10% or more of the Read tokens | Remove version-aware reuse from phase 2 |
| H4 | 30% or more of the Read bytes go to files that three or more sessions read | The persistent index needs a different reason |
| H5 | Cache rewrites with no compaction are 10% or more of all cache write tokens | No work on cache churn |
| H6 | The thread prefix, carried by all calls, explains 25% or more of the cache reads of subagents | No work on subagent start cost |
| H7 | The calibration has a median relative error of 15% or less on the test sessions | Report byte shares only, no token estimate for single items |
| H8 | The carry model explains the measured cache reads to within 20% (median of the threads) | Do not report carry cost by source |

After the run, section 7.1 will hold the results, with the failed hypotheses.

## 8. Later phases

| Phase | Content | Gate |
|---|---|---|
| 2 | Hooks in monitor mode and a local OpenTelemetry receiver. Then the reductions that the baseline supports: symbol and range retrieval with handles, structured diagnostics, merged ranges | Each reduction has a paired before and after measurement |
| 3 | Persistent index (own SQLite file with FTS5, tree-sitter for C, Rust and Go), invalidation by digest, budgeted retrieval, optional AI summaries | The owner approves each upload of source and each paid run |
| 4 | Experimental runtime on the Messages API: observation masking, checkpoints, eviction rules, replay with items removed | Approved budget |
| 5 | Install and remove of the integration with a settings backup, the Conqueror screens, the modes | Tests against the installed Claude Code version |
| 6 | Full benchmark (arms A to I of the brief), data, paper draft | Approved budget and fixed protocol |

Arms that cost money need the approval of the owner before the first run. The plan for phase 2 is
written after the baseline results, because the results select its content.

## 9. Assumptions of the brief that this plan questions

1. **Context paging.** The paging idea exists in at least four papers. In Claude Code the engine cannot
   remove an item from the active context. Paging is thus only useful there as retrieval with handles.
   Eviction rules are tested in the experimental runtime only.
2. **Eviction saves money.** Each change of the prompt prefix makes a new cache write at 1.25x or 2x. A
   carried token costs 0.025x to 0.1x in each call. Eviction of an item pays only when its remaining
   carry is larger than the write of all content after it. Section 7 measures both sides.
3. **AI summaries.** This repository has a hand-made summary already (the code map in `CLAUDE.md`).
   Detector `cross_session_read` shows whether sessions read the same files again in spite of it.
4. **A learned controller.** TokenEconomizer covers this area. It comes last, and only if simple rules leave a gap.
5. **Token count as the target.** The reports give cost classes next to each token count.

## 10. Security and privacy

- The engine has no network code. `deny.toml` bans network crates for it.
- Transcripts, logs and source are untrusted data. The engine never turns their text into an instruction.
- Reports hold sizes, hashes, paths and IDs. `--redact` removes the paths. No report holds prompt text.
- The engine reads only the paths on its command line. It follows no link out of them (phase 2 adds the scope checks for source).
- Installation into the Claude Code settings (phase 2) is opt-in, makes a backup, and changes only its own entries.
- The engine does not read the Claude credentials, does not intercept traffic and does not change usage accounting.

## 11. What is left to the builder

- The module layout of the crate and the internal types.
- The text layout of the summary.
- The method to skip record types that the profiler does not use, if the full parse is slow.
