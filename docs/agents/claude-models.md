# How Claude divides work between models

Claude uses two models for one task. Each role has one job. Opus at high effort is the default planner, because
it costs less than Fable. Use Fable as the planner only for a difficult design task (give `"planner": "fable"`).

| Role | Model | Job |
| --- | --- | --- |
| Planner | Opus, high effort (Fable for difficult design) | Reads the task, the spec and the code. Writes the plan: the steps, the files for each step, the risks and the checks. Decides how difficult each step is. Gives ideas and makes the design decisions. Does not write code. |
| Hard coder | Opus | Writes the code for difficult steps: threading, Win32 and COM, file operations that can lose user data, process isolation, the installer, Bare internals, macOS ports. |
| Coder | Sonnet | Writes the code for normal steps: UI wiring, tests, fixtures, tools, small core changes, documents. |
| Reviewer | Opus | Reads the diff of each task against the plan and the spec. Finds bugs and data-loss risks. Sends the findings back to the coder. |

## Procedure

1. The planner reads the task in TASKS.md and writes a plan to `docs/plans/<task-slug>.md`.
2. The planner marks each step `hard` or `normal`, and names the files of each step.
3. Opus writes the code for the `hard` steps. Sonnet writes the code for the `normal` steps.
4. The coder builds the Conqueror target and runs ctest after each step.
5. Opus reviews the complete diff of the task.
6. The coder fixes each confirmed finding. Then the coder builds and tests again.
7. The coder writes the HANDOFF.md entry and marks the task in TASKS.md.

## How to run it

The saved workflow `.claude/workflows/conqueror-task.js` runs this procedure for one task. Give it the
task as `args`:

```
{ "task": "Folder sizes (after deepseek's scanner)", "slug": "m5-folder-sizes", "build": "build-claude" }
```

To run more tasks at the same time, run one workflow for each task. Give each task its own build
folder. Do not run two tasks at the same time when they change the same files. Run no more than two tasks at
the same time, because each task uses a large quantity of the usage limit.

## Rules for each agent

- Obey AGENTS.md, CLAUDE.md and the rules in TASKS.md.
- Change only the files that the plan names. Use small, exact edits, because other sessions can change
  the same files at the same time.
- Do not commit. The owner commits.
- Write in ASD-STE100 Simplified Technical English (see CLAUDE.md).
