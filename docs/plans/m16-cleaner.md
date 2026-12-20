# Milestone 16: Cleaner

Status: the tool is built (Ravager, steps 1 to 7 of `..\Ravager\DESIGN.md`), and the first version of the screen
is built (2026-12-20). The plan of the screen is `docs/plans/m16-clean-screen.md`. Where that plan and this draft
disagree, that plan is correct: Ravager moves the items to the Recycle Bin, not the transfer engine, and the
quarantine is not built. Read the spec section "Cleaner" first.

## Goal

The Cleaner finds space that the user can get back, and tells the user why each item is safe or not safe to
remove. It finds more than a usual cleaner:

- Build output of projects (`target`, `node_modules`, `build*`, `bin`, `obj`, `.vs`, `__pycache__`, `.venv`).
- Shader caches (DirectX, NVIDIA, AMD, Intel, Steam, game engines).
- Caches of apps, browsers, package managers and AI tools.
- Old sessions and logs of AI tools, and AI models that the user did not load for a long time.
- Folders that an uninstalled app left behind, old installers, crash dumps and old logs.
- Large files and folders that nobody opened for a long time.

The Cleaner never removes an item without the approval of the user. The learned model only sorts and explains.
It does not decide by itself.

## How we develop it (owner decisions, 2026-12-18)

The Cleaner is a large piece of work. We develop it first as a separate, lightweight project, with its own
repository and tests. Then Conqueror builds its UI over it.

- The Cleaner is a command-line tool only. It ships as one program file, with the rule pack and the two models
  inside the file. It has no UI, no service and no installer.
- The language is Go (the preference of the owner). Go gives a short development time, memory safety, one small
  program file and an easy port to macOS.
- The tool contains the scanner, the rule pack, the detectors and the hybrid ranker (a neural network and a tree
  model). The training tools are in Python. They run offline and are not shipped.
- Conqueror starts the program, reads its output and shows the Cleaner view. No pipe server and no background
  process are necessary.
- In Conqueror, the tool only finds and scores. Conqueror removes the items through its transfer engine, so the
  journal and Undo stay the same. The `clean` command of the tool is for use without Conqueror.
- "Lightweight" means that the program has no large runtime (no Python, no ONNX Runtime). The network is small,
  and the program has its own inference code.
- The tool is Ravager (`ravager.exe`), in `..\Ravager` (owner). Its design is in `..\Ravager\DESIGN.md`, which
  has the details of the scanner, the rule pack, the output format and the two models. If this plan and that
  file disagree about the tool, that file is correct.

### Commands of the tool (draft)

| Command | Job |
|---|---|
| `scan [paths] --json` | Find the candidates. Write one JSON line for each candidate and for the progress |
| `explain <path>` | Give the group, the scores and the reason for one path |
| `clean --from <file> [--dry-run]` | Move the listed items to the Recycle Bin. Examine each item again first |
| `feedback <keep or clean> <path>` | Record a decision of the user for the ranker |
| `rules` | List the rules and the detectors, with the version of the rule pack |

The JSON format and the exit codes have a version number and stay stable, because Conqueror depends on them.

## Open-source tools that are close

No open-source cleaner that we found uses a trained model to find unused files. The tools below each do one part.
Read their rules and their method, and do not copy their code without a license check.

| Tool | What it does | Use for Conqueror |
|---|---|---|
| BleachBit (GPLv3) | Rules in CleanerML for known cache and log locations | Rule ideas. Its license does not let us bundle its files in a closed build |
| winapp2.ini (community) | A large rule database for Windows apps, used by BleachBit and CCleaner | An optional import from a file that the user selects. Check its license before we bundle it |
| kondo (MIT) | Finds build output of projects from marker files | The model for the project detectors |
| npkill (MIT) | Finds old `node_modules` folders | Same as kondo, for Node only |
| Czkawka | Duplicates, empty folders, temporary files, large files, broken files | Conqueror already has duplicates (milestone 14) |
| Bulk Crap Uninstaller (Apache 2.0) | Finds folders and registry keys that an uninstalled app left | The model for the orphan detector |
| Jharu, Sifty, ExtremeCleaner | New tools for AI and developer caches. Sifty can ask a local LLM about file metadata | Ideas only. We did not examine their code |

## Detection layers

Each layer gives candidates. One candidate can have signals from more than one layer.

1. **Known locations (rule pack).** A versioned data file, `res/clean/rules.yaml`. A rule has a path pattern, the
   owner app, a category, "regenerable: yes or no", and the processes that must not run during a clean. Examples:
   `%LOCALAPPDATA%\D3DSCache`, `%LOCALAPPDATA%\NVIDIA\DXCache`, the `Cache`, `Code Cache` and `GPUCache` folders of
   Electron apps, `%LOCALAPPDATA%\npm-cache`, the pnpm store, pip and uv caches, `~\.cargo\registry`, the Go module
   cache, NuGet, Gradle and Maven caches, the Hugging Face hub cache, Ollama and LM Studio models, and the session
   folders of AI coding tools.
2. **Project detectors.** A marker file identifies a project and its regenerable folders. For example, `Cargo.toml`
   gives `target`, `CMakeLists.txt` gives `build*`, a `.sln` gives `bin`, `obj` and `.vs`. In a git working tree, a
   folder is a strong candidate only when git ignores it. The age of a project is the newest write time of its
   tracked files, from the git column code (`git.c`).
3. **Orphans.** A folder in `%APPDATA%`, `%LOCALAPPDATA%` or `%PROGRAMDATA%` whose owner app is not installed. The
   installed apps come from the Uninstall registry keys and the Store packages, through a new `plat_apps` area.
   Also: installers in Downloads whose product is installed, crash dumps, Windows Error Reporting files, old logs.
4. **Staleness.** The last time a file was used. Read the last access time only when the volume records it. Else use
   the write time, the watch history (`watch.c`) and the recent files (`shell_recent.c`). Large folders come from
   the folder-size scanner (`dirsize.c`).
5. **Hybrid ranker.** A neural network and a tree model on the device give two scores for each candidate: "safe to
   remove" and "the user wants to remove it". See the next section.

## The hybrid ranker

Two models work together (owner decision, 2026-12-18). Each model does the part where it is better. No model reads
file contents.

1. **A neural network for names.** A small network reads the path and a sample of the file names in the folder. It
   gives a vector that tells what the folder looks like: a cache, build output, logs or user work. It finds the
   caches of apps that no rule lists.
2. **A tree model for the decision.** Gradient-boosted trees take that vector and the numeric signals: size, file
   count, file type mix, the ages, "regenerable", "ignored by git", "owner installed", and the rules and detectors
   that matched. The trees give the two scores and the reason.
3. **Training labels.** Make the labels automatically from the rule databases, the project detectors and fixture
   machines. Send no data from the machine of a user. There is no telemetry.
4. **Learning on the device.** The tree model learns from the Keep and Clean decisions of the user. The tool
   stores the decisions in its own data folder.
5. Optional, off by default: ask a local model (for example through Ollama) to explain an unknown folder. Send only
   names, sizes and dates, never file contents.

Every score shows its reason in words, for example "Cache of Discord, regenerable, last used 7 months ago".

## Safety rules

- Put each candidate in one of three groups. **Safe**: a rule or a detector says it is regenerable. **Review**:
  old, orphaned or suggested by the model only. **Protected**: never offered.
- The model can move an item from Safe to Review. It can never move an item to Safe by itself.
- Protected paths include user documents and pictures, tracked files of git working trees, `.ssh`, password
  stores, wallets, game saves, virtual machine disks, and the memory and settings folders of AI tools. The session
  logs of AI tools are Review, not Safe.
- Do not follow junctions or symbolic links. Count hard links once. Do not read online-only cloud files.
- Skip a cache while its owner app runs, and name the app (Restart Manager, as in `recover.c`).
- Move removed items to the Recycle Bin or to the Cleaner quarantine, through the transfer engine and its journal,
  so Undo works. The quarantine keeps items for a number of days that the user sets.
- When an item is larger than the Recycle Bin, ask before a permanent delete, and show the size.
- Use `ConquerorAdmin.exe` for one elevated operation, as for other operations.
- Show the full list in a dry run before each clean. A scheduled clean is an automation rule (milestone 11) and
  cleans Safe items only.

## User interface

- The `:clean` command and a Cleaner view in a tab, with the groups, the categories, the sizes and the reasons.
- The disk space map (`diskmap.c`) colours candidates.
- Each item has Clean, Keep and "Keep always". "Keep always" adds the path to an exclusion list.
- The wording goes in `docs/notes/m16-cleaner-wording.md`.

## Planned files

In the separate project: the scanner, the rule pack, the detectors, the ranker, the commands and the training
tools. That project decides its own layout. The list of installed apps is also read there.

In Conqueror: `clean.c` (it starts the program, reads the JSON lines and has the candidate model) and `ui_clean.c`
(the view). The installer ships the Cleaner program. Add each file to the code map in CLAUDE.md when it is made.

## Exit criteria

1. On a fixture machine with seeded junk, the Cleaner finds all seeded Safe items and most seeded Review items.
2. On the protected fixture set, the Cleaner offers no item.
3. Every clean that does not use a permanent delete can be undone.
4. A junction in a candidate folder leaves its target unchanged.
5. A full scan of the reference system finishes in a measured time, and the UI stays responsive during the scan.
