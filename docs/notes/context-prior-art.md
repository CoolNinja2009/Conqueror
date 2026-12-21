# Context engine: prior art and novelty matrix

This note belongs to `docs/plans/m19-context-engine.md`. It records what exists already, so that the
context engine does not present a known technique as new. Date of the check: 2026-12-21.

## How to read this note

Each row has a verification level:

- **Read**: an agent opened the abstract page or the official page and took the claim from it.
- **Snippet**: the claim comes from a search result only. Open the source before you cite it.

No row was reproduced by us. A number in this note is a claim of its authors, not our result.
The full text of the papers was not read. Read the full paper before the research paper cites a method detail.

## Papers that the brief named (all Read, abstract level)

| Reference | What it does | Claim of the authors | Code |
|---|---|---|---|
| [The Complexity Trap, 2508.21433](https://arxiv.org/abs/2508.21433) | Hides old observations and does not summarise them | Cost about half of the raw agent on SWE-bench Verified, with the solve rate of LLM summaries | Promised, no link |
| [SWE-Pruner, 2601.16746](https://arxiv.org/abs/2601.16746) | A 0.6B model selects lines for a goal that the agent states | 23-54% fewer tokens on SWE-bench Verified | [Repository](https://github.com/Ayanami1314/swe-pruner) |
| [SWE-Pruner Pro, 2607.18213](https://arxiv.org/abs/2607.18213) | A keep-or-prune head on the hidden states of the agent model | Up to 39% fewer tokens, open-weight models only | None |
| [TokenEconomizer, 2610.22732](https://arxiv.org/abs/2610.22732) | Uses experience again across task sequences, as a black box around Claude Code, Codex and Copilot CLI | Token cost down 18.4-30.9% at comparable success | None |
| [Token Reduction Is Not Cost Reduction, 2607.12161](https://arxiv.org/abs/2607.12161) | Compares three reduction methods with unmodified Claude Code | The largest cut (38.4% of tool-output tokens) made the billed cost 6.8% higher. Token cut and cost cut correlate at r = 0.15 | None |
| [Beyond Token Savings, 2609.32961](https://arxiv.org/abs/2609.32961) | About 35,000 runs of compression policies on three open-weight models | One third of the tokens made runs 20-80% slower on Terminal-Bench with Qwen | None |
| [LLMLingua-2, 2403.12968](https://arxiv.org/abs/2403.12968) | Token classifier that compresses natural-language prompts | 2-5x compression on meeting and QA data. No source code workload | [Link](https://aka.ms/LLMLingua-2) |
| [Lost in the Middle](https://aclanthology.org/2024.tacl-1.9/) | Position of the relevant item in a long context | Best at the start or the end, worst in the middle | None on the page |
| [LocAgent, 2503.09089](https://arxiv.org/abs/2503.09089) | Code graph with agent tools for localisation | 92.7% file-level localisation with a fine-tuned open model | [Repository](https://github.com/gersteinlab/LocAgent) |
| [TVCACHE, 2602.10986](https://arxiv.org/abs/2602.10986) | Caches tool results by state, for RL post-training | Up to 70% hit rate. Not a development-time result | None |
| [CacheBlend, 2405.16444](https://arxiv.org/abs/2405.16444) | Uses KV caches of chunks again with partial recompute | TTFT 2.2-3.3x lower. Open-weight serving only | [LMCache](https://github.com/LMCache/LMCache) |
| [Aider repository map](https://aider.chat/docs/repomap.html) | Ranked map of files and symbols in a token budget (default 1k) | No benchmark on the page | Part of Aider |

## Other work that the check found (all Snippet)

| Area | Work | What it does |
|---|---|---|
| Usage reports | [ccusage](https://npmjs.com/package/ccusage) | Tokens and cost per day and session from the Claude Code transcripts. No cause attribution |
| Usage reports | [Tokenwise](https://skillsmp.com/creators/lohani-mohit/tokenwise/skills-tokenwise) | Local analyser that flags files read two times or more |
| Output reduction | [rtk](https://github.com/rtk-ai/rtk) | Changes commands in a PreToolUse hook and filters their output. It is installed on the PC of the owner |
| Output reduction | [AgentDiet, 2509.23586](https://arxiv.org/abs/2509.23586v2) | Removes waste from trajectories. Claims 21.1-35.9% lower cost |
| Symbol retrieval | Serena, [claude-context](https://milvus.io/pt/blog/claude-context-reduce-claude-code-token-usage.md), [jCodeMunch](https://pypi.org/project/jcodemunch-mcp/1.21.6/), [PindeX](https://github.com/phash/PindeX), SDL-MCP | MCP servers with an LSP, vector or tree-sitter index. Their savings numbers are self-reported |
| Paging | [MemGPT](https://arxiv.org/pdf/2310.08560), [Pichay, 2603.09023](https://arxiv.org/abs/2603.09023v1), [ClawVM, 2604.10352](https://arxiv.org/abs/2604.10352), [Contextual Memory Virtualisation, 2602.22402](https://arxiv.org/abs/2602.22402) | Paging of context with faults, typed pages and several resolutions. The last one has a Claude Code implementation |
| Waste measurement | [CORVUS, 2607.22711](https://arxiv.org/pdf/2607.22711) | Reports that 26% of the file reads of one model were re-reads, and removes them |
| Waste measurement | [The Hidden Costs of Forgetting, 2610.35496](https://arxiv.org/pdf/2610.35496) | Refetch rate and its cost under flat and cache-aware prices |

## Feature matrix

| Feature of the brief | Exists already | What can be ours |
|---|---|---|
| Usage totals per session | Yes (ccusage, the OpenTelemetry metrics of Claude Code) | Nothing. We reuse the idea |
| Repeated-read detection | Yes (CORVUS, Tokenwise) | Nothing as an idea. See the cost attribution row |
| Cost attribution to causes with cache-aware prices | Not found. This absence is a Snippet-level result | Candidate 1 below |
| Command output reduction | Yes (rtk, AgentDiet, SWE-Pruner) | Only a measured comparison. rtk is a baseline arm |
| Symbol index with an MCP server | Yes (many) | Only source spans with a version check, and an independent evaluation |
| Repository map with ranking | Yes (Aider) | Nothing |
| Context paging with faults and page levels | Yes (Pichay, ClawVM, MemGPT) | Not the idea. Possibly the result that it does not pay in Claude Code. See candidate 3 |
| Observation masking | Yes (The Complexity Trap) | Nothing. It is a baseline in the experimental runtime |
| Micro-skills learned across sessions | Yes (TokenEconomizer) | Only the evidence and expiry rules |
| "Token savings are not cost savings" | Yes (2607.12161, 2609.32961) | We must repeat it on our data, not claim it |

## Candidate contributions

These are hypotheses. None is a claim of novelty until the full papers are read and the experiments are done.

1. **Cause attribution with cache-aware cost.** A profiler that assigns estimated cost to causes (first
   delivery, cache write again, carry in later calls, output) and to detector classes, with a
   provenance label on each number. The check found tools for totals and for repeated reads, but none that
   joins both with cache prices.
2. **Token calibration from usage deltas.** The token count of new context between two calls is known
   from the official usage fields. A fit of these deltas against the delivered bytes gives a token
   estimate for each item with no tokenizer of the closed model. We must search for earlier use of this method.
3. **An admission-first decision rule.** With cache reads at 0.025x to 0.1x of the input price, the
   carry of an item is cheap and a changed prefix is expensive. The rule states when eviction pays and
   when only admission control pays. The measured result can be negative for eviction in Claude Code.
4. **Independent evaluation.** Cost per verified task for rtk, a symbol server and our engine in
   matched arms. The existing tools report only their own token counts.

## Names

- "TokenScope" is in use ([arXiv 2607.01235](https://arxiv.org/pdf/2607.01235), Netis/TokenScope and two
  PyPI packages). We do not use it. The part is named the context profiler.
- "Context Virtual Memory" is near "Contextual Memory Virtualisation" (2602.22402). We use "context
  pages" for the concept and cite the paging work.
- "Context amplification factor", "Repository Context Compiler" and "semantic delta protocol": no exact
  use was found. "Context debt" is in loose use in two articles. Define each term before use.
