# Milestone 19: the context engine

Status: phases 0 and 1 and the free reports are complete. Section 7.4 holds the decision: the context
profiler stays, the retrieval and policy parts are closed. Date: 2026-12-21.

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

### 7.1 Results (run of 2026-12-21)

Data: 200 files, 54 sessions, 14,418 API calls, Claude Code 2.1.345 to 2.1.353. The run took 1.2 seconds.
The session that built the profiler is in the data. All costs are list-price estimates, not a bill.

| Price class | Tokens (measured) | Estimated cost | Share |
|---|---|---|---|
| Uncached input | 29,444 | $0.12 | 0.0% |
| Cache writes, 5 minutes | 26.8 million | $118.00 | 10.0% |
| Cache writes, 1 hour | 25.2 million | $225.09 | 19.1% |
| Cache reads | 2,836 million | $546.74 | 46.4% |
| Output | 14.5 million | $287.40 | 24.4% |
| Total | | $1,177.34 | |

Cost by source (estimated). "First" is the write of the item, or the input cost of the first call for a
prefix. "Carry" is the cache reads of the item in later calls. The sources explain 96.7% of the total.

| Source | First | Carry | Output | Sum | Share |
|---|---|---|---|---|---|
| Text that the model writes (with thinking and tool inputs) | $92.61 | $118.08 | $287.40 | $498.08 | 42.3% |
| Bash results | $63.08 | $103.63 | | $166.71 | 14.2% |
| Thread prefix (system prompt, tool definitions, instructions, first message) | $44.23 | $122.16 | | $166.39 | 14.1% |
| Context after a compaction | $27.54 | $109.61 | | $137.15 | 11.6% |
| Read results | $35.96 | $59.27 | | $95.23 | 8.1% |
| Other input (user text, attachments, images) | $24.22 | $30.92 | | $55.14 | 4.7% |
| Grep, PowerShell and other tools | $5.0 | $6.3 | | $11.3 | 0.9% |
| Not attributed | | | | $39.05 | 3.3% |

| ID | Result | Verdict |
|---|---|---|
| H1 | Cache reads are 46.4% of the estimated cost | Supported |
| H2 | Read results are 38.6% of the tool-result tokens. Bash results are 53.4% | False |
| H3 | Exact duplicate reads are 1 of 2,278 (0.0%). Repeat requests for an unchanged file are 89 (8.0% of the Read tokens) | False |
| H4 | 28.6% of the Read bytes go to files that three or more sessions read | False (near the limit) |
| H5 | 39 rewrites hold 12.9% of the cache write tokens. 25 of them follow a time gap | Supported |
| H6 | The thread prefix is 31.5% of the cache reads of subagents (18.0% for main threads) | Supported |
| H7 | Median error 13.2% (12.2% to 14.9% by model). The 90th percentile is 72% to 133% | Supported for totals only |
| H8 | The carry model gives 0.953 of the measured cache reads (median of 187 threads, 0.89 to 0.98) | Supported |

Limits of these results:

- H7: the estimate of one item can be wrong by more than 100%. Use the token estimates for sums, not for one result.
- H8: the check is partly circular. The prefix and the output are measured from the same context sizes.
  The check is strong for the total, and weaker for the split between the tool sources.
- When these reports ran, the price table had no higher price for long prompts, and images had no tokens. Both are there since 2026-12-25.
- Image parts (1,042 in Read results) have no token estimate. They are in "Other input".
- The error flag was set on 421 results. No input was sent again unchanged after an error (`retry_loop` is 0).
- 276 large Read results (12% of the reads) hold 57% of the Read tokens.
- This repository has a code map in `CLAUDE.md`, and rtk was active. There is no arm without them.

### 7.2 What the results change

1. **The ceiling for retrieval is low on this workload.** All Read results cause 8.1% of the estimated
   cost. All tool results together cause 23.2%. A system that removes half of the Read tokens saves about
   4%, before its own cost. The goal of the brief (50% fewer tokens through retrieval) is not reachable here.
2. **The persistent index and the AI summaries (phase 3) have no support from this baseline.** H3 and H4
   are false, and the Read share is small. They stay in the plan as a hypothesis for other workloads (a
   repository with no code map, tasks that explore much). They are not built before such data exists.
3. **The largest source is the text of the model itself (42.3%).** A token that the model writes is paid
   three times: as output, as a cache write in the next call, and as carry. The engine cannot make thinking
   shorter. It can only remove work that needs output (fewer commands to write, fewer calls).
4. **The number of calls multiplies all carry.** A call carries about 197,000 tokens on average. 10,049 of
   the 14,418 calls end in one Bash command. Each call that a composite operation removes saves the carry
   of the full context. This is a better target than the size of single results.
5. **The fixed parts are 25.7%** (thread prefix and context after a compaction). The prefix is about
   69,000 tokens for each thread. For subagents it is 31.5% of their cache reads. The engine can measure
   the parts of the prefix and show which tool servers, skills and instruction files cause it.
6. **Cache rewrites are real but small** (about 4% of the cost). Most follow a pause of the user that is
   longer than the cache lifetime. The profiler reports them. No policy is planned.
7. **Bash before Read (the rule of H2).** The Bash results are small already (rtk is active, and one
   result of 10,049 is large). The lever is their count, not their size. See point 4.

Phase 2 thus starts with these items, in this order:

1. Hooks in monitor mode and the OpenTelemetry receiver, to repeat these numbers from the stable sources.
2. A prefix report: the size of the system prompt, the tool definitions and the instructions for each thread kind.
3. A round-trip report: sequences of calls that one composite read-only operation can replace, with their carry cost.
4. A simulation of the compaction limit on the traces: carry saved against write cost. It cannot show the loss of quality.
5. Range retrieval for large files only (the 276 large reads), as the one retrieval item with data behind it.

The first controlled experiment (paired runs with and without one reduction) needs API money. It waits
for the approval of the owner, with a stated budget.

### 7.3 Results of the free reports (all projects, run of 2026-12-21)

Data: all 68 project folders of the owner, 390 sessions, 41,881 API calls, estimated list cost $3,799.
The run took 4.4 seconds. The reports are specified in section 8.1.

**Comparison of projects.** Shares of the estimated cost, in percent.

| Project | Calls | Cost | Model text | Bash | Thread prefix | After compaction | Read | Other input | Other tools |
|---|---|---|---|---|---|---|---|---|---|
| Conqueror | 14,444 | $1,181 | 42 | 14 | 14 | 12 | 8 | 5 | 2 |
| Wallpaper project | 12,047 | $1,149 | 48 | 14 | 16 | 5 | 3 | 6 | 2 |
| Bare | 2,849 | $282 | 48 | 11 | 14 | 12 | 4 | 4 | 1 |
| LAI | 2,078 | $183 | 46 | 13 | 19 | 12 | 2 | 3 | 2 |
| BareSplorer | 2,165 | $174 | 45 | 15 | 9 | 14 | 5 | 8 | 3 |
| Ravager | 1,392 | $125 | 41 | 8 | 16 | 9 | 13 | 4 | 3 |
| NaturalCalculator | 536 | $106 | 54 | 4 | 17 | 0 | 13 | 3 | 2 |
| Fest-Cast | 1,288 | $101 | 45 | 10 | 34 | 0 | 2 | 3 | 4 |
| ray | 531 | $37 | 37 | 26 | 20 | 3 | 0 | 12 | 2 |
| 59 smaller folders | 4,548 | $462 | 50 | 7 | 18 | 4 | 4 | 5 | 5 |
| Total | 41,878 | $3,799 | 46 | 13 | 16 | 8 | 5 | 5 | 2 |

Read results cause 5.3% of the total. The highest project values are about 13% (Ravager and
NaturalCalculator). No project reaches the 15% limit of the decision rule.

**Prefix report.** The prefix of a main thread has a median of 79,154 tokens (90th percentile 201,604).
A subagent prefix has a median of about 53,000 to 56,000 tokens. The request records of this Claude Code
build hold the composition. For the mean prefix it is: system prompt 9%, tool definitions 42% (53 tools,
about 106,000 bytes), first messages 49%. The share of the first messages is high because some threads
start with a long earlier history. The tool definitions by server, as mean bytes for each thread:
built-in 57,775, the browser pane 21,809, the artifacts server 10,348, the turn tools 5,125. The tool
definitions thus cause about 6% to 7% of the total estimated cost, and more than half of them are
built-in. Class: reconstructed (the tokens are divided by bytes).

**Round-trip report.** There are 476 runs of read-only calls. They hold 972 avoidable calls (2.3% of
all calls). The upper limit of the saving is $29.30, which is 0.8% of the total. 17.3% of the calls
hold two or more tool calls already. 60.2% of the calls are shell calls, but most of them are not read-only.

**Compaction simulation.** Estimated cost of all projects with a fixed compaction limit:

| Limit | Compactions | Reads | Writes | Compaction | Total with output |
|---|---|---|---|---|---|
| 100,000 | 5,270 | $933 | $773 | $7,330 | $9,959 |
| 150,000 | 1,738 | $1,054 | $812 | $2,883 | $5,671 |
| 200,000 | 1,007 | $1,207 | $822 | $1,886 | $4,837 |
| 300,000 | 384 | $1,495 | $829 | $796 | $4,042 |
| None | 0 | $3,141 | $835 | $0 | $4,898 |

The real traces have 134 compactions and an estimated cost of $3,799. One simulated compaction costs
about $1.40 to $2.10, mostly for the summary output and the write of the new context. The simulation is
weak evidence only: it does not reproduce the real cost, its two lowest limits are below the context
size after a compaction, and it cannot show a loss of quality. Its one stable result is the direction:
a lower limit did not make the estimated cost lower than the real policy.

### 7.4 Decision (2026-12-21)

1. **The retrieval part is closed.** The rule of section 8.1 is not met: Read results cause 5.3% of the
   estimated cost in all projects, and 13% at most in one project. Range retrieval, the persistent
   index, the AI summaries and the context pages are not built. Section 7.2, point 4, is also not
   supported: the batch of read-only calls has an upper limit of 0.8%.
2. **No eviction or compaction policy is built.** The simulation gives no saving, and Claude Code gives
   no control of the active context.
3. **The largest source is outside the engine.** The text of the model causes 46% of the estimated
   cost in all projects. The model choice and the effort level control it, not a context tool.
4. **The context profiler stays.** It is small (about 3,300 lines, one dependency), it runs in seconds,
   and it gave each number of this section at no API cost. Its cost-by-source table is the one part for
   which the prior-art check found no existing tool.
5. **Possible savings are in the configuration.** The tool definitions of servers that a session does
   not use (the browser pane and the artifacts server are about 30% of the tool definition bytes) and
   pauses longer than the cache lifetime are the two causes that the owner can change. Each is a few
   percent of the estimated cost.

This decision is for the workloads of one user at list prices. A different workload (a large repository
with no code map, or tasks that only explore) can give a different result. Run the comparison on such
traces before this decision is used for them.

## 8. Later phases

The decision of section 7.4 closed the retrieval and policy parts of phases 2 to 6. The table stays as
the record of the first plan. Section 8.1 was built.

| Phase | Content | Gate |
|---|---|---|
| 2 | Hooks in monitor mode and a local OpenTelemetry receiver. Then the reductions that the baseline supports: symbol and range retrieval with handles, structured diagnostics, merged ranges | Each reduction has a paired before and after measurement |
| 3 | Persistent index (own SQLite file with FTS5, tree-sitter for C, Rust and Go), invalidation by digest, budgeted retrieval, optional AI summaries | The owner approves each upload of source and each paid run |
| 4 | Experimental runtime on the Messages API: observation masking, checkpoints, eviction rules, replay with items removed | Approved budget |
| 5 | Install and remove of the integration with a settings backup, the Conqueror screens, the modes | Tests against the installed Claude Code version |
| 6 | Full benchmark (arms A to I of the brief), data, paper draft | Approved budget and fixed protocol |

Arms that cost money need the approval of the owner before the first run. The plan for phase 2 is
written after the baseline results, because the results select its content.

### 8.1 The free reports (specification, 2026-12-21)

These four additions to `profile` use the existing traces only. They decide if the retrieval part continues.

**Comparison of projects (`--each`).** With `--each`, each path on the command line is one row. A row
has: the calls, the sessions, the estimated cost, the share of each source (model text, Bash, thread
prefix, context after a compaction, Read, other input, other tools), the Read share of the tool-result
tokens, the share of repeat read requests and the cross-session share. The last row is the total. A
`--min-calls <n>` option puts the smaller paths into one row "others".

Decision rule, fixed before the run: the retrieval part (range retrieval, index, summaries) continues
only if Read results cause 15% or more of the estimated cost in the total of all projects, or in two or
more projects that have 500 calls or more. If not, it is closed.

**Prefix report.** For each thread kind (main thread, and subagents by `agentType` from the `.meta.json`
file next to the transcript), report the number of threads, the prefix size (median, 90th percentile,
maximum, measured as the context size of the first call), and the first cost and carry cost of the
prefix. Then find the composition: read the keys (not the content) of the `api-request` and
`api-request-shape` records. If they hold the system prompt and the tool definitions, report their bytes:
system prompt, tool definitions by server (the `mcp__<server>__` name part, and "built-in"), the number of
tools, and the first messages. Divide the measured prefix tokens between the parts by their bytes (class
`reconstructed`). If the records do not hold this, the composition is `unavailable`, and the report says so.

**Round-trip report.** A read-only call is a call whose tool calls are all Read, Grep or Glob, or a
Bash or PowerShell command from a fixed list of read-only programs with no output redirection and no
second command. A run is two or more read-only calls in sequence in one thread. For a run of length L,
the avoidable calls are L - 1. This is an upper limit, because a later read can depend on an earlier
result. The saved cost of an avoidable call is the cache read cost of its context. Report the runs by
length, the avoidable calls, the cost upper limit and its share of the total. Also report, as measured
numbers, the share of calls with two or more tool calls and the calls by their tool pattern (one Bash,
one Read, several tools, no tool) with the carry cost of each pattern.

**Compaction simulation.** For each thread, replay the measured growth of the context with a compaction
limit of 100,000, 150,000, 200,000 and 300,000 tokens, and with no limit. When the context goes above
the limit, the simulation adds one compaction: one more call that reads the full context, an output of
the median size of the real summaries, a new context of the median size after the real compactions,
and a recovery cost. The recovery cost is measured: the Read tokens in the ten calls after a real
compaction, minus the mean Read tokens of ten calls. Report for each limit the number of compactions
and the estimated cost of reads, writes, compaction and recovery, next to the real cost. The simulation
cannot show the loss of quality, and the report says so.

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
