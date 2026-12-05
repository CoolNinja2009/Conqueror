# Working on BareSplorer

Read PRODUCT_SPEC.md for product requirements and README.md for the implemented milestone and build instructions. This is a standalone Windows application using the neighboring Bare framework. Keep file handling and Windows integration in this repository.

Use wide Win32 APIs for filesystem paths and convert to UTF-8 at the Bare UI boundary. Keep user files intact during development. Exercise navigation and future file operations in disposable fixture directories. Keep build output, captures and personal filesystem listings out of commits.

Build the BareSplorer target after changes. For visual changes, inspect a Bare capture and a short recording with real interactions. A fixed-clock recording checks transitions visually. Measure live frame times separately before claiming performance targets. For directory navigation, check an empty folder, nested folder, invalid path, Back and Up.

## Working with other assistants

Several assistants share this repository. Take tasks only from TASKS.md, stay inside the files your task names, and log what you did in HANDOFF.md. UI work and complex Windows or file-handling work belong to claude. Each assistant's full instructions are in `docs/agents/` (`gemini.md`, `freebuff.md`, `chatgpt.md`).
