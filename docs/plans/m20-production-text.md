# Milestone 20: Production text (design)

Owner request, 2026-12-22. Tasks: TASKS.md, milestone 20. Status: Parts A to E and the text check are done
(2026-12-22). TASKS.md lists what is open. Section 2 records the state before the work.

## 1. Intent

A person who installs Conqueror must see a finished product. The text of the app, the installer and the public
documents must read as the work of one careful writer. The production build must contain nothing that comes from
the development process: no milestone numbers, no assistant names, no test data and no developer tools.

This milestone changes text and package contents. It adds no feature and it removes no feature.

### Goals

- One voice in all text that a user reads: the app, the installer, the program properties and README.md.
- Less text on the screen. A line stays only when the user needs it at that moment.
- A production build (the installer and the source archive) without development material.
- A check in the build that stops the old defects when they come back.

### Non-goals

- HANDOFF.md, TASKS.md, `docs/plans/` and `docs/notes/` keep their text. They are work documents. They stay in the
  repository and stay out of the production build.
- The Git history stays as it is. Two old commits have a `Co-Authored-By` line of an assistant. A history edit
  changes each hash, so do it only on an owner request.
- The "AI tools" category of the Clean screen stays. It names a kind of cache on the disk of the user.
- No translation. The text stays English.
- The `SPLORER_` names in the build files stay. A user does not see them.

## 2. What the audit found (2026-12-22)

The numbers below come from `grep` on the work tree. They are a start list, not a full list.

### 2.1 Text in the app

`tools/list_text.ps1` lists 5,190 text entries in the app and the installer. The command table in
`src/ui_commands.c` has the largest share. The text has no sales words and no exclamation marks. The defects are
of a different kind: the text has two voices, and some lines are not natural English.

| Defect | Examples in the code today | Where |
|---|---|---|
| Two voices for one meaning | "Couldn't", "could not", "can not" and "Can't" all occur | `ui_transfer.c`, `ui_tools.c`, `ui_download.c`, `ui_arc.c` |
| Two words for one thing | "permanently" and "for good"; "app" and "program"; "PC" and "computer" | `ui_safety.c`, `ui_ops.c`, `ui_net.c` |
| Lines that are not natural English | "A scan or a clean works now."; "The history of the cleans is clear."; "The disk did not take the mark of the internet."; "A rule cleans now." | `ui_clean.c`, `ui_settings.c`, `ui_download.c` |
| Internal names | "ravager.exe", "ConquerorOpen.exe", "\".ravager-long\" folder", "(RAM only)" | `ui_clean.c`, `ui_fm.c`, `ui_arc.c` |
| A bare error code as the reason | "Couldn't make the rules file (Windows error 0x%08X)." | `ui_rules.c`, `ui_transfer.c`, `ui_safety.c`, `ui_fm.c` |
| Instructions that stay on the screen | "Double-click a file to open it or a folder to zoom. Space for Quick look. Alt+P for preview. Right-click for actions." | `ui_tools.c`, `ui_quick.c`, `ui_panels.c` |
| Long help below a setting | The help of "Calculate folder sizes automatically" has three sentences | `ui_settings.c` |
| Conversation | "Good morning"; "Everything else has room to spare." | `ui_home.c`, `ui_chrome.c` |
| A dash as a separator | `"%s  —  %s"`, `" — "` in the terminal title | `ui_arc.c`, `ui_term.c` |
| One message in several places | "Wait for the archive to finish updating, then try again." occurs three times | `ui_arc.c`, `ui_ops.c` |

`src/ui_net.c` has sample data near line 806 (a user "Ana", fixed fingerprints, the code "482 913 027"). The
environment variable `CONQUEROR_NET_SHEET` shows it, for captures. A release build has this code too.

### 2.2 The installer and the program properties

- The wizard text in `cmake/NSIS.template.in` is plain. The welcome page ends with "Click Next to continue.",
  which the Next button already tells.
- `src/app.rc` gives version data to `Conqueror.exe` and `ConquerorPlayer.exe` only. `LegalCopyright` holds a
  licence name ("AGPL-3.0-or-later") and not a copyright line. `CompanyName` is absent.
- The other programs (`ConquerorArc.exe`, `ConquerorDoc.exe`, `ConquerorOpen.exe`, `ConquerorAdmin.exe`,
  `ConquerorVLC.exe`, `ConquerorRemote.exe`, `ravager.exe`) have no version data. Their Properties sheet and their
  row in Task Manager are empty.

### 2.3 What the production build contains

- `cmake/packaging.cmake` does not install `ConquerorContext.exe`. The build still copies it next to
  `Conqueror.exe`, so a ZIP of the build folder contains it. It reads the session traces of AI agents. It is a
  developer tool.
- The repository root has assistant files: `AGENTS.md`, `CLAUDE.md`, `GEMINI.md`, `agent_tasks/`,
  `docs/agents/`, `docs/superpowers/`, `.claude/workflows/`, HANDOFF.md and TASKS.md. A source archive made with
  `git archive` contains all of them.

### 2.4 The public documents

README.md has 840 lines. Its sections follow the milestones ("What works (milestone 1, Navigation)", "Search
(milestone 2, in progress)"). A reader learns the order of the work before the reader learns what the product
does. Design detail, test procedures and measurements are in the same file.

## 3. Decisions

1. **STE stays, and natural English comes first.** The rule of CLAUDE.md stays: the wording notes decide the
   words, and STE decides the sentence structure. A line that follows STE and that no person says is a defect.
2. **Contractions are correct in app text.** Use "can't", "couldn't", "doesn't" and "isn't", as Windows 11 does and
   as the older wording notes do. Do not use "can not". Documents keep the full forms.
3. **Home has no greeting.** The date stays. "Good morning" and "Everything else has room to spare." go. The
   line below the date tells only what needs attention, and it is empty when nothing does.
4. **An error code is a detail.** A message tells what occurred and what to do. The code comes last, in the form
   "(error 5)", only when a person from support can use it.
5. **The user never reads the name of a helper program.** "ravager.exe is not next to Conqueror" becomes a
   sentence about the feature: "Clean isn't installed. Install Conqueror again."
6. **Assistant files stay in the repository and stay out of each archive.** The assistants need the files for
   their work. `.gitattributes` marks them `export-ignore`.
7. **`ConquerorContext.exe` is a developer tool.** It gets a build option that is off in a production build.

## 4. The voice rules

Part A writes these rules to `docs/notes/product-voice.md`. The area wording notes then refer to that note.

1. Write sentence case. Use no exclamation mark.
2. Tell the result first. Then tell the next step, if there is one.
3. A toast has two sentences or fewer. The help below a setting has one sentence.
4. Use one term for one thing. The note has the list: "app" (not "program"), "PC" for this machine and
   "computer" for a different machine, "permanently" (not "for good"), "folder", "item".
5. Use the present tense for a state and the past tense for a result: "A scan is running." and "Moved 12 items
   to the Recycle Bin."
6. Do not explain a standard gesture. Double-click, right-click and the arrow keys need no line on the screen.
   A shortcut belongs in the tooltip or the menu row of its command.
7. Use the middle dot (` · `) between two values on one line. A dash is correct only as the mark of an empty value.
8. Write each message one time. Two places that tell the same thing use the same constant.

Examples from the audit:

| Now | After |
|---|---|
| A scan or a clean works now. The rule did not clean. | A scan or a clean is running, so the rule didn't run. |
| The history of the cleans is clear. | Clean history cleared. |
| The disk did not take the mark of the internet. | Windows couldn't mark this file as downloaded from the internet. |
| Conqueror can not find the Downloads folder. Type a folder. | Conqueror can't find your Downloads folder. Enter a folder. |
| Item unavailable. Refresh Tree and try again. | That item isn't there now. Refresh, then try again. |
| Deleted 3 of 5 items for good. Windows reported error 5. | Deleted 3 of 5 items permanently. 2 couldn't be deleted (error 5). |

## 5. The parts

Each part is one task in TASKS.md. Parts A and D have no dependency. Part B needs Part A. Part F comes last.

### Part A: the voice note and the string list

1. Write `docs/notes/product-voice.md` from section 4, with the term list.
2. Write `tools/list_text.ps1`. It prints each string literal with words from `src/ui_*.c`, `src/play/ui.c`,
   `src/clean.c`, `src/sizes.c` and `cmake/NSIS.template.in`, with the file and the line.
3. Save no output of the tool in the repository. The tool gives the work list of Part B.

### Part B: the text of the app

Do one area in one commit. Change the wording note of the area in the same commit. The areas, largest first:

1. Commands: the labels and help texts of `table[]` in `src/ui_commands.c`.
2. Archives: `src/ui_arc.c`, with `docs/notes/m5-wording.md`.
3. File operations, transfers and safety: `src/ui_ops.c`, `src/ui_transfer.c`, `src/ui_safety.c`, `src/ui_dnd.c`.
4. Settings, Home and the chrome: `src/ui_settings.c`, `src/ui_home.c`, `src/ui_chrome.c`, `src/ui_panels.c`,
   `src/ui_files.c`, `src/ui_history.c`.
5. Clean, the tools and Git: `src/ui_clean.c`, `src/clean.c`, `src/ui_tools.c`, `src/ui_timeline.c`,
   `src/ui_gitdiff.c`.
6. Media, Quick look and the player: `src/ui_quick.c`, `src/ui_getplayer.c`, `src/play/ui.c`.
7. Network, remote locations and downloads: `src/ui_net.c`, `src/ui_remote.c`, `src/ui_download.c`.
8. The editors, rules and plugins: `src/ui_coder*.c`, `src/ui_vedit*.c`, `src/ui_rules.c`, `src/ui_plugins.c`,
   `src/ui_workspace.c`.

Rules for the pass:

- Change text only. Do not change a command word, an argument name or a format specifier (`%s`, `%d`).
- Keep each warning about data loss. A shorter line must not hide that a delete is permanent.
- After a text change, look at the screen. A longer line can break a layout, and a shorter line can leave a gap.
- The macOS preview uses the same command table. Build the Mac target after area 1 if a Mac is available. If
  not, record this in HANDOFF.md.

### Part C: the installer and the program properties

1. Add `CompanyName`, a copyright line ("Copyright (C) 2026 <owner name>") and `OriginalFilename` to `src/app.rc`.
   The owner gives the name for the copyright line.
2. Give each helper program version data with its own `FileDescription` (for example "Conqueror archive
   worker"). Use one `.rc` template with a definition for each target.
3. Remove "Click Next to continue." from the welcome page. Read each component description against the voice note.
4. Read the Installed apps entry (name, publisher, version, icon) on a clean machine.

### Part D: the contents of the production build

1. Add the option `CONQUEROR_DEV_TOOLS` (default `ON`). With `OFF`, the build does not make `ConquerorContext.exe`.
   `tools/make_installer.ps1` sets it to `OFF`.
2. Put the sample data of `src/ui_net.c` (`CONQUEROR_NET_SHEET`) behind the same option. Search `src/` for other
   `getenv` calls that exist only for captures or tests, and do the same for each one that shows false data.
3. Add `export-ignore` lines to `.gitattributes` for `AGENTS.md`, `CLAUDE.md`, `GEMINI.md`, `agent_tasks/`,
   `docs/agents/`, `docs/superpowers/`, `.claude/`, HANDOFF.md and TASKS.md.
4. Search the staged install folder for these words: the assistant names, "milestone", "TODO", "FIXME" and
   "HANDOFF". Search the text files, and search the programs with a strings tool. Record each match and its cause.
5. Add this rule to AGENTS.md: a commit message has no trailer that names an assistant.

### Part E: README.md

1. Write README.md again for a person who wants to use or build Conqueror. The order: what it is (two
   sentences), one screenshot, the install, the features by area, the build, the tests, the licence.
2. Remove each milestone number and each "in progress" label. Tell what works now.
3. Move the design detail and the measurements to `docs/notes/`. Keep each fact. Give a link from README.md.
4. Keep the limits. A feature that works only on Windows x64, or only with a helper installed, says so.
5. Aim for 250 lines or fewer.

### Part F: the check

1. Write `tools/check_text.cmake` on the pattern of `tools/check_plat.cmake`, and add the `check_text` test. It
   fails when a string literal in the files of Part A contains one of these: "can not", "for good", an
   exclamation mark at the end of a sentence, a dash between two words, the name of a helper program or the
   name of an assistant.
2. Capture each main screen in Liquid, Normal and Nexus with the new text. Compare each capture with the old one
   for cut text.
3. Install the production build on a clean machine. Do the search of Part D, step 4, on the installed folder.

## 6. Risks

- **A test compares a text.** Some tests can compare a toast or a help text. Search `tests/` for each line before
  a change, and change the test in the same commit.
- **A rule or a plugin reads a label.** Command words do not change, so rules files stay valid. Labels can
  change.
- **A shorter text loses a safety fact.** The reviewer reads each changed line of a delete, an overwrite, a
  network key or a plugin sheet against the old line.
- **The work is large.** 5,190 entries. Part B is eight commits, so each review stays small.

## 7. Exit criteria

1. `check_text` passes, and it is part of `ctest`.
2. Each line in the table of section 2.1 has no example left in the code.
3. The installed folder of the production build has no match for the search of Part D, step 4, or each match
   has a recorded cause.
4. Each installed program shows a description, a version and a copyright line in its Properties sheet.
5. A source archive from `git archive` has none of the files of decision 6.
6. README.md has no milestone number and 250 lines or fewer.
7. The captures of Part F show no cut text in the three appearances.
8. The Conqueror target builds, and `ctest` passes.
