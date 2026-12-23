# Working on Conqueror

Read the code map in CLAUDE.md before you search the code. It tells where each feature and source file is. Keep the map correct: when you add, remove, move or rename a source file, or when a row is wrong, change the map in the same commit. You can always change CLAUDE.md for this, also when your task does not name it. The steps are in its section "Keep this map current".

Read PRODUCT_SPEC.md for product requirements and README.md for the implemented milestone and build instructions. This is a standalone Windows application using the neighboring Bare framework. Keep file handling and Windows integration in this repository.

Use wide Win32 APIs for filesystem paths and convert to UTF-8 at the Bare UI boundary. Keep user files intact during development. Exercise navigation and future file operations in disposable fixture directories. Keep build output, captures and personal filesystem listings out of commits.

Keep all Windows code in `src/plat/`. Code outside `src/plat/` must not include Windows headers or call Win32, COM or Shell APIs. Use the `plat_*` interface from `src/plat/plat.h` and the other `src/plat/plat_*.h` headers. If the interface does not have a function that you need, add it to `src/plat/` (with its Windows code in `src/plat/win/`). The `check_plat` build target and the `check_plat` test stop a build that breaks this rule. See `docs/notes/platform-layer.md`.

Use commands from the registry for menu, palette and toolbar actions. Add an action as one row in `src/ui_commands.c` and call it with `ui_cmd`. Do not add a second code path for an action that a command already does. Text in the address bar that starts with `:` is a command. Typing, completion and the arrow keys never run a command. Only Enter (or Run in the review sheet) runs it.

Build the Conqueror target after changes. For visual changes, inspect a Bare capture and a short recording with real interactions. A fixed-clock recording checks transitions visually. Measure live frame times separately before claiming performance targets. For directory navigation, check an empty folder, nested folder, invalid path, Back and Up.

## Working with other assistants

Several assistants share this repository. Take tasks only from TASKS.md, stay inside the files your task names, and log what you did in HANDOFF.md. UI work and complex Windows or file-handling work belong to claude; deepseek takes tests, core code and tools that a task names. Each assistant's full instructions are in `docs/agents/` (`deepseek.md`, `gemini.md`, `freebuff.md`, `chatgpt.md`).

Do not name an assistant in a commit message. Do not add a trailer or a line that names one, such as a "Co-Authored-By" line of an assistant or a "Generated with" line.
