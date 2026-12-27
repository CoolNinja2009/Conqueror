# Plan: Milestone 11, Lua scripts and the rules engine leftovers

Task: the task list, Milestone 11, "Lua 5.4 scripts on the registry with a time limit; rules from downloads, archives or
peers stay disabled until reviewed." Specification: PRODUCT_SPEC.md, "Automation". The rules engine is done
(`docs/plans/m11-rules-engine.md`, `docs/notes/rules.md`). This task also does five leftovers of the review of the
rules engine (section 2.9), and the live checks that the review fixes did not get (the work log, 2026-12-17, "Rules
engine review fixes").

Build folder: `build-m11-lua` only. Configure it one time with
`cmake -S . -B build-m11-lua -G "Visual Studio 17 2022" -A x64` when it does not exist. The m10 editor workflow
(`build-m10-editor`), and after it m10-safe-saving, change `CMakeLists.txt`, `THIRD_PARTIES.md`,
`cmake/packaging.cmake`, `src/ui_commands.c`, `src/ui_cmdline.c`, the work log and the task list at the same time.
In these files, read the file again just before each edit, and make small, exact edits. Do not revert or reformat
lines that this task did not write. Do not commit.

## 1. What exists now

- `src/rules.h`, `src/rules.c`: `RuleActionKind` has `RULE_ACT_SCRIPT` and `RuleAction.script` (the file name).
  `rules_set_script_runner(RulesScriptRunner)` is a gate: while no runner is set, `script:` gives the error "Lua
  scripts come in a later version." (rules.c near line 944). No code sets a runner. `tests/test_rules.c` line 410
  expects this error.
- `src/rules_engine.c`: `rules_reload` (near line 1411) lists `*.yaml` and `*.yml` (`is_rules_name`), reads each
  file with `read_bytes`, and skips a file that it cannot read (`if (!l->text) continue;`). The file then is not
  `present`, so the loop after it deletes its `rule_files` row (`post_file_row(..., true)`) and its rules go away.
  This is leftover (b).
- `process_pending` (near line 966) checks `GIVE_UP_MS` only when the open for reading fails. `on_item` calls
  `pending_refresh` for each new event of the item, and that moves `ready` forward. An item that changes all the
  time never reaches the check. This is leftover (c).
- `rules_needs_dry_run` and `rules_accept` use the hash of the rule only (`hex_of`). `rules_accept` saves the hash
  of the rule in `S.set` now, not the version that the user saw.
- `src/ui_rules.c`: the run state machine (`ST_IDLE`, `ST_ASK`, `ST_RUN`, `ST_WAIT`) and `Step` (one `ui_cmd_run`
  call). `plan_build` gives a script action one failed step ("Lua scripts come in a later version."). In
  `step_run` (near line 578), a file step that starts no job is logged `RULE_ITEM_SKIPPED` when `ui_cmd_run`
  returns true. This is leftover (a).
- `src/ui_transfer.c`, `transfer_into` and `ui_xfer_drop`: these return with no job and only a toast for "can't go
  inside itself", "already in this folder", a destination inside an archive (`ui_arc_add`), and a failure of
  `job_start_checked`. `ui_cmd_run` returns true for all of them.
- `src/ui_cmdline.c`, `update()`: completion for `CMD_ARG_CHOICE`, paths, URL and peer. `:run` has one
  `CMD_ARG_TEXT` argument with `many` (all words that are left). There is no completion for rule names. This is
  leftover (d).
- In `ST_ASK` (the dry run sheet), new runs of the same rule stay in the engine queue and run later as their own
  runs. This is leftover (e).
- `src/ui_arc.c`: extraction does not copy the Mark of the Web of the archive to the files that it writes.
- `src/plat/plat_sync.h`: `plat_thread_start`, `plat_thread_join(t, ms)`, `plat_thread_free` (does not stop the
  thread). `plat_file.h`: `plat_path_info`, `plat_dir_open`, `plat_zone_id`.

## 2. Design decisions

### 2.1 Lua 5.4 in the build

- Take the newest 5.4 release from `https://www.lua.org/ftp/`. On 2026-12-17 the page lists `lua-5.4.9.tar.gz`
  with SHA-256 `2335b6c582a52654f94612bf10d2f4672805d05329aa6568b1d8cd9e5c6fb8e6`. Download the file one time,
  calculate its SHA-256 (`cmake -E sha256sum`), and compare it with the value on the lua.org page. If the two
  values are not the same, stop and report it. Do not use Lua 5.5.
- `FetchContent_Declare(lua URL https://www.lua.org/ftp/lua-5.4.9.tar.gz URL_HASH SHA256=... DOWNLOAD_EXTRACT_TIMESTAMP
  ON SOURCE_SUBDIR no-cmake-build)`, then `FetchContent_MakeAvailable(lua)`. Put the block after the libyaml block,
  with a comment in the same style ("To update: ...").
- `add_library(lua54 STATIC ...)` with these files of `${lua_SOURCE_DIR}/src` only: `lapi.c lcode.c lctype.c
  ldebug.c ldo.c ldump.c lfunc.c lgc.c llex.c lmem.c lobject.c lopcodes.c lparser.c lstate.c lstring.c ltable.c
  ltm.c lundump.c lvm.c lzio.c lauxlib.c lbaselib.c lcorolib.c lmathlib.c lstrlib.c ltablib.c lutf8lib.c`. Do not
  compile `lua.c`, `luac.c`, `linit.c`, `liolib.c`, `loslib.c`, `loadlib.c` or `ldblib.c`. Then the io, os,
  package and debug libraries are not in the program at all. Compile as C, `/W0 /utf-8` (as for yaml). Include
  folder `${lua_SOURCE_DIR}/src` as `SYSTEM PUBLIC`. Link `lua54` to `splorer_core`.
- The tarball has no license file. The MIT notice is the comment at the end of `src/lua.h` ("Copyright (C)
  1994-... Lua.org, PUC-Rio" and the permission text). In CMake, read `lua.h`, take the text from
  "Copyright (C)" to the end of that comment with `string(REGEX MATCH ...)`, and write it with `file(WRITE)` to
  `${CMAKE_BINARY_DIR}/notices/lua.txt`. Stop the configure with `message(FATAL_ERROR ...)` when the match is
  empty.
- `cmake/packaging.cmake`: add `"${CMAKE_BINARY_DIR}/notices/lua.txt|Lua.txt"` to `splorer_notices`. Add "Lua" to
  the comment above the list.
- `THIRD_PARTIES.md`: a row "[Lua](https://www.lua.org/) 5.4.9 | Lua scripts in rules | MIT | fetched by CMake
  (official release, checked against the SHA-256 on lua.org), built into Conqueror.exe without the io, os,
  package and debug libraries, with `licenses/Lua.txt`".

### 2.2 Where scripts are, and their review

- A script is a `*.lua` file directly in the rules folder (not in a subfolder). A rule names it:
  `- script: sort.lua`. The name must end in `.lua`, must not have `\`, `/`, `:` or `..`, and is 1 to 100
  characters. Else rules.c gives the error "A script must be a .lua file in the rules folder, such as sort.lua."
- Remove the gate `rules_set_script_runner` and the type `RulesScriptRunner` from `rules.h` and `rules.c`. No code
  calls it. A `script:` action always parses now. Set `Rule.changes_files` to true for a rule with a script
  action: a script can change files, so the dry run applies.
- `rules_reload` lists `*.lua` files too (`is_rules_name` gets `.lua`; add `is_script_name`). A `.lua` file gets
  a `FileState` and a `rule_files` row, with the same sources and the same review rules as a rules file (plan
  m11-rules-engine 2.6): new and not made by Conqueror, a `Zone.Identifier` with `ZoneId` 3 or more, or
  `rules_import` gives "needs review". `rules_import` accepts `.lua`. A `.lua` file is not parsed as YAML.
- `RuleFileInfo` gets `bool script`. The review sheet shows a `.lua` file as it shows a rules file (the text, read
  only, monospace), with the origin line and "Turn on" and "Keep off". The notice text becomes "A new rule file or
  script needs review."
- A rule with a script action runs only when each of its scripts is present and reviewed:
  - A script file that needs review: `rules_status` gives `RULE_STATUS_NEEDS_REVIEW`.
  - A script file that is not in the folder: `rules_status` gives `RULE_STATUS_OFF` and the message "The script
    sort.lua is not in the rules folder." (`RuleState.msg`).
- An archive gap: a reviewed `local` file stays reviewed when its bytes change (the user edits it). A Conqueror
  extraction that replaces `sort.lua` in the rules folder must not keep this trust. New engine function
  `void rules_arrived(RuleSource source)`: at the next reload, each rules or script file that is new or whose bytes
  changed since the last reload gets this source and needs review. `src/ui_arc.c` calls
  `rules_arrived(RULE_SRC_ARCHIVE)` when an extraction or a drag out of an archive ends with a destination that is
  the rules folder or inside it (new `bool rules_in_folder(const wchar_t *path)`). The Mark of the Web for
  extracted files in general is out of scope (write it in "Open").

### 2.3 The version of a rule (dry run and accept)

- New `void rules_version(const RuleSet *set, int i, uint8_t out[32])`. For a rule with no script action it is
  `Rule.hash` (so the accepted rows of the rules engine stay valid). For a rule with script actions it is the
  SHA-256 of `Rule.hash` followed by the `bytes_hash` text of each script, in the order of the actions. Compute it
  in `rules_reload` and keep it in `EngSet` (an array of 32-byte values).
- `rules_needs_dry_run` compares `accepted` with the version. An edit of a script shows the dry run again.
- `rules_accept(file, name, const uint8_t version[32])`: it saves the version only when it is the version in the
  set now. Else it returns false and saves nothing. `ui_rules.c` keeps the version of the run when it builds the
  dry run, and `same_version()` compares versions, not `Rule.hash`.
- New `char *rules_script_read(const char *name, size_t *len)` (UI thread): it reads the script, calculates the
  SHA-256 of the bytes, and returns the bytes only when the file is reviewed and the hash is the `bytes_hash` of
  the last reload. Else it returns NULL and starts a reload notice. The script runs from these bytes in memory, so
  a change after the check does not run (no time-of-check to time-of-use gap).

### 2.4 The script runtime (`src/script.c`, `src/script.h`, in `splorer_core`, no Bare, no Win32)

Each script run has its own `lua_State` on its own thread (the script thread). The reason: the instruction hook
cannot stop a long call inside a C function (for example `string.find` with a bad pattern on a long string). On the
UI thread this would freeze the window. On its own thread, the UI stays live, and the watchdog can give up on the
thread.

The sandbox:

- Open only these libraries with `luaL_requiref`: base, `coroutine`, `string`, `table`, `math`, `utf8`.
- Set to nil: `dofile`, `loadfile`, `require`, `collectgarbage`, `string.dump`. Replace `print` with
  `conqueror.log`.
- Replace `load` with a wrapper that always uses mode `"t"` (text only) and the sandbox environment when the
  script gives no `env`. A binary chunk ("\27Lua") gives the error "Scripts can't load bytecode."
- Load the script itself with `luaL_loadbufferx(L, text, len, "=sort.lua", "t")`.
- Replace `pcall` and `xpcall` with wrappers: when the run is stopped (time, instructions, memory or cancel), the
  wrapper raises the error again. A script cannot catch the stop.
- Wrap `string.find`, `string.match`, `string.gmatch` and `string.gsub` (and the same methods of strings): a
  subject longer than 1 MB gives the error "The text is too long for a pattern (1 MB at most)."
- `lua_setwarnf` to a function that adds the warning to the log. No output goes to stdout or stderr.
- A memory limit: a `lua_Alloc` that counts bytes and returns NULL above 64 MB.

The limits (`ScriptLimits`, with these defaults; tests give smaller values):

| Limit | Default | When it is reached |
|---|---|---|
| instructions | 200 000 000 (count hook each 10 000) | error "The script ran too long." |
| script time | 10 s of wall-clock time, without the time that the script waits for a command call | the same error |
| memory | 64 MB | "The script used too much memory." |
| command calls | 1000 for each run | "The script ran too many commands." |
| log lines | 100 lines of 200 bytes | more lines are dropped |
| `conqueror.list` | 5000 entries | the list stops |
| script file | 256 KB | "The script file is too big." |

- The hook (`LUA_MASKCOUNT`) adds the count, reads `plat_ticks_ms`, and checks the cancel flag. After a stop, it
  sets the hook count to 1, so the next instruction raises the error again. Coroutines get the hook of the thread
  that makes them (Lua 5.4 copies it in `lua_newthread`); a test checks this.
- The watchdog: the UI thread checks the script each frame. When the script time is over the limit by 2 s and the
  script is not in a command call, the run is "failed: the script did not stop in time", the UI goes on, and the
  script is abandoned: the thread keeps a reference, and it frees the `lua_State` when the C call ends and the hook
  stops it. `script_free` never waits more than 2 s.

The API in Lua (one global table `conqueror`; the wrappers are a short Lua prelude that calls `conqueror.run`):

```lua
conqueror.items      -- the items of the run: { path, name, stem, ext, dir, is_dir, size, modified, created }
                     -- times are seconds since 1970 (UTC); size in bytes
conqueror.rule       -- the rule name
conqueror.trigger    -- "folder", "schedule", "hotkey", "context", "download", "transfer", "peer", "manual"
conqueror.peer, conqueror.url   -- or nil
conqueror.dry_run    -- true while the dry run sheet is made: commands are not done
ok, res = conqueror.run(command, items, ...)   -- command: "move", "tab new"; items: nil, a path or a list of paths;
                     -- ... : the other words, each one word. res: { done, failed, skipped, message }
conqueror.move(items, folder)   conqueror.copy(items, folder)   conqueror.delete(items)
conqueror.notify(text)          conqueror.open_tab(folder)
conqueror.log(text)             -- also print(...)
conqueror.info(path)            -- { is_dir, size, modified, created } or nil
conqueror.list(folder)          -- { { name, path, is_dir, size, modified }, ... }
conqueror.now()                 -- seconds since 1970
conqueror.date(seconds)         -- { year, month, day, hour, min, sec, wday } in local time
```

- `conqueror.run` sends the call to the UI thread and waits. The UI thread finds the command (`cmd_find(name, sub)`
  for "tab new", else `cmd_find(name, NULL)`), and runs it through the same `Step` code as a rule action (2.5). So
  a script can run only commands with `CMD_IN_RULES`, never deletes permanently, and never gets a sheet. A word is
  never parsed again: a file name with `;` or `{` stays one word. Path words and items must be full paths after
  `path_normalize`. A refused call returns `false, { message = "This command can't run in a script." }`; it does
  not raise an error.
- `conqueror.info` and `conqueror.list` read on the script thread through `plat_path_info` and `plat_dir_open`.
  The script cannot read file contents or write files except through commands.
- The C functions must not hold `malloc` memory or a lock across a Lua call that can raise an error (Lua uses
  `longjmp`). Use `luaL_Buffer` or userdata, or copy into fixed buffers before the wait.

The C interface (`script.h`):

```c
typedef struct ScriptLimits { uint64_t instructions; uint32_t time_ms, memory_mb, calls; } ScriptLimits;
void script_default_limits(ScriptLimits *out);
typedef struct ScriptStart {
    const char *name;                 /* "sort.lua", for the messages */
    const char *text; size_t len;     /* the reviewed bytes (copied) */
    const char *rule, *trigger, *peer, *url;
    const char *const *paths; int npaths;
    bool dry_run;
    ScriptLimits limits;
    void (*wake)(void *ctx); void *ctx;   /* called from the script thread when a call waits or the script ends */
} ScriptStart;
typedef struct ScriptCall {           /* a command call that waits for the UI thread (UTF-8, owned by the script) */
    char command[64];
    int argc; const char *argv[CMD_MAX_ARGS];
    int npaths; const char *const *paths;
} ScriptCall;
typedef struct ScriptAnswer { bool ok; int done, failed, skipped; char message[256]; } ScriptAnswer;
typedef enum ScriptState { SCRIPT_RUNNING, SCRIPT_CALL, SCRIPT_DONE, SCRIPT_FAILED } ScriptState;

Script     *script_start(const ScriptStart *s);
ScriptState script_poll(Script *s, const ScriptCall **call);   /* SCRIPT_CALL: answer it with script_answer */
void        script_answer(Script *s, const ScriptAnswer *a);
bool        script_overdue(Script *s);       /* the watchdog: over the time limit by 2 s, not in a call */
void        script_cancel(Script *s);
int         script_log(Script *s, const char **lines, int cap);   /* valid until script_free */
const char *script_error(Script *s);         /* the error of SCRIPT_FAILED, "" else */
void        script_free(Script *s);          /* cancels, waits 2 s at most, then abandons the thread */
```

### 2.5 Scripts in a rule run (`src/ui_rules.c`)

- `plan_build`: a script action becomes one `Step` with `kind = STEP_SCRIPT` and the script name.
- The dry run: when the run needs a dry run and has a script step, the run goes to a new stage `ST_DRY`. Each
  script step runs with `dry_run = true`. Each call of the script is answered on the UI thread: the call becomes a
  temporary `Step` (the same command lookup and the same checks as a real call), its dry run lines are added
  (`dry_line`), and the answer is `ok` with `done` = the number of items. Then the stage is `ST_ASK`. Under the
  lines of a script, the sheet says: "The script decides what to do when it runs. Its run can be different from
  this list." When the script fails in the dry run, the run is logged `failed` with the error, the sheet does not
  open, and the toast is "Rule "{name}" did not run. The script {file} stopped: {error}."
- The real run: `step_run` for a script step reads the bytes (`rules_script_read`), starts the script, and returns
  "waits". In `ST_WAIT`, each frame:
  - `SCRIPT_CALL`: when `blocked()`, wait. Else build the temporary `Step` from the call, run it with the code of
    `step_run` (the same `ui_cmd_run` path in the unattended mode), wait for its job outcome with the same code,
    log its items (`take_outcome`), and answer the script with the counts.
  - `SCRIPT_DONE`: add the log lines of the script as run log items (action "log", outcome done), then go to the
    next step.
  - `SCRIPT_FAILED`: one log item "script", outcome failed, with the error in the run message. The steps after it
    do not run.
  - `script_overdue`: `script_free` (abandon), log "failed: the script did not stop in time".
- `ui_rules_shutdown` frees a running script (`script_free`) before `rules_engine_stop`. A script thread never calls
  the database, Bare or the command registry.
- The Rules sheet, the Rules tab: a "Scripts" group after the rules. Each `.lua` file has its state ("On", "Needs
  review", "Can't read it now") and a "Review" button when it needs review.

### 2.6 The leftovers of the rules engine review

(a) Failed, not skipped. New in `ui_commands.h`:

```c
typedef enum UiNote { UI_NOTE_NONE, UI_NOTE_NOTHING_TO_DO, UI_NOTE_REFUSED } UiNote;
void   ui_cmd_unattended_note(UiNote note, const char *why);   /* in the unattended mode only */
UiNote ui_cmd_unattended_last(char *why, int cap);             /* the note of the last ui_cmd_run */
```

`ui_cmd_unattended_begin` clears the note. Set it in these places:

| Place | Note | why |
|---|---|---|
| `transfer_into`, all items are in the folder already | `NOTHING_TO_DO` | "It's already in this folder." |
| `transfer_into`, a folder into itself | `REFUSED` | "A folder can't go inside itself." |
| `paste_start` / `job_start_checked` fails | `REFUSED` | "Couldn't start. Nothing was changed." |
| `ui_xfer_drop`, a destination inside an archive | `REFUSED` | "A rule can't put items into an archive." In the unattended mode, do not call `ui_arc_add`. |
| `ui_xfer_drop`, a transfer runs or the question is open | `REFUSED` | "Another transfer runs." |
| `ui_ops_delete_paths`, the job does not start | `REFUSED` | the toast text |
| `unattended_refuses` | `REFUSED` | "This command can't run in a rule." |

In `step_run`, a file step with no job is `RULE_ITEM_SKIPPED` only when `ok` and the note is `NOTHING_TO_DO`.
Else it is `RULE_ITEM_FAILED`. Keep the first `why` of the run, and `finish` adds it to the message:
"1 of 1 failed: A folder can't go inside itself."

(b) `rules_reload` keeps the old state of a file that it cannot read for a moment:

- `FileState` keeps the last bytes that were read (`char *text; size_t len`), and `bool stale`.
- When `plat_dir_open` of the rules folder fails: change nothing (no file is removed, the set stays) and return -1.
- When the read of a listed file fails with `PLAT_ERR_FILE_NOT_FOUND` or `PLAT_ERR_PATH_NOT_FOUND`: the file is
  not present (it went away after the listing).
- When the read fails for another reason (a sharing violation, access denied, a lock): the file is present and
  `stale`. Parse the kept bytes, and keep the kept `bytes_hash` (the review state does not change). A file with no
  kept bytes (not read before) is present, has no rules, and gets no row yet.
- Remove a file (`post_file_row(..., true)`) only when the folder listing does not have it.
- `rules_reload` returns -1 when a file is stale. Then `ui_rules.c` reloads again after 2 s, 5 times at most in a
  row. `RuleFileInfo.stale` shows "Conqueror can't read this file now. It uses the last version that it read."
  under the file in the Rules sheet.
- Free the kept bytes when the file goes away and in `rules_engine_stop`. A file is 256 KB at most and there are
  200 files at most.

(c) `process_pending` applies `GIVE_UP_MS` before the check `p->ready > now`: when `now - p->first > GIVE_UP_MS`,
drop the item, and write a run log row `missed` with the message "Missed: the item changed for 10 minutes." Add
`void rules_engine_set_give_up_ms(uint32_t ms)` for tests (0 gives the default).

(d) Completion for `:run`. New in `ui_rules.h`: `int ui_rules_names(const char *prefix, UiRuleName *out, int cap)`,
with `UiRuleName { char name[128], file[260], state[24]; }`. It gives the rules of `rules_acquire` whose name starts
with the prefix (case is not important), then the rules whose name has the prefix in it. In `ui_cmdline.c`
`update()`, `CMD_PART_ARG`: when `M.cur.def->id == UC_RUN`, add one `ROW_CHOICE` row for each name (title the name,
detail "file - state", icon `IC_PLAY`). The argument takes all words that are left, so the prefix is all text
after ":run " and the completion replaces all of it. Check how `cmd_cursor` gives `M.cur.word` for a `many`
argument; when it gives only the last word, use the text from the start of the argument. A completion never runs
the rule; only Enter runs it.

(e) Events that join the waiting run. New in `rules_engine.h`:
`int rules_join_queued(RuleRun *run, int max_items, int *missed)`. Under the lock, it takes from the queue each run
of the same file, name and version whose trigger is `folder`, `schedule`, `download` or `transfer` (hotkey,
context and manual runs are separate actions of the user and stay in the queue). It adds their paths to
`run->paths` (no duplicates, case is not important), up to `max_items` in all. It counts the items that do not fit
in `missed`, releases the set references of the joined runs, and writes one `missed` row when `missed > 0`. It
returns the number of items that it added. In `ST_ASK`, each frame, `ui_rules.c` calls it with
`RULES_DRY_RUN_ITEMS` (200). When it adds items, the plan and the dry run lines are made again (`plan_build`,
`dry_build`), and the answer stays 0. Rules with a script action do not join (their dry run would run the script
again); their runs wait in the queue and run after the answer.

## 3. Steps

### Step 1 (hard): Lua in the build and in the installer

Files: `CMakeLists.txt`, `THIRD_PARTIES.md`, `cmake/packaging.cmake`.

1. Download `lua-5.4.9.tar.gz` (or the newest 5.4.x on `https://www.lua.org/ftp/`) to a folder under `%TEMP%`,
   calculate the SHA-256, and compare it with the lua.org page. Stop on a difference.
2. Add the FetchContent block, the `lua54` library, the link to `splorer_core`, and the notice from `lua.h`
   (2.1).
3. Add the `THIRD_PARTIES.md` row and the notice entry in `cmake/packaging.cmake`.

Checks: the configure and `cmake --build build-m11-lua --config Release` pass; `ctest --test-dir build-m11-lua -C
Release` passes (with `check_plat`). `build-m11-lua\notices\lua.txt` has the copyright and the permission text.
`cmake --install build-m11-lua --config Release --prefix %TEMP%\conq-lua-install` (or cpack) gives
`licenses\Lua.txt`. `dumpbin /symbols` of `lua54.lib` (or a link map) has no `luaopen_io`, `luaopen_os`,
`luaopen_package` or `luaopen_debug`.

### Step 2 (hard): the script runtime

Files: `src/script.c` (new), `src/script.h` (new), `CMakeLists.txt` (add `src/script.c` to `splorer_core` and
`script` to the test list), `tests/test_script.c` (new).

1. The sandbox, the allocator, the hook, the limits, the `pcall` and `xpcall` wrappers, the pattern wrappers and
   the `load` wrapper of 2.4.
2. The script thread, the call channel (one call at a time, under a `PlatLock`, with a `PlatEvent` for the
   answer), the wake function, cancel, the watchdog, and abandon with a reference count.
3. The `conqueror` table and the Lua prelude of 2.4.
4. `tests/test_script.c`, headless, with an answer loop in the test that acts as the UI thread:
   - The sandbox: `io`, `os`, `package`, `debug`, `require`, `dofile`, `loadfile`, `collectgarbage` and
     `string.dump` are nil; `load("return 1")` works; `load("\27Lua...")` fails with "Scripts can't load
     bytecode."; a script file that starts with `\27Lua` fails to load.
   - The limits: `while true do end` stops with "The script ran too long." (small instruction limit); the same with
     a small time limit and a big instruction limit; `while true do pcall(function() while true do end end) end`
     stops; a busy loop in a coroutine stops; `string.rep("x", 1 << 30)` gives the memory error and the process
     goes on; a pattern on a 2 MB string gives the pattern error; the 1001st call gives the call error.
   - The calls: a script calls `conqueror.move({p1, p2}, dest)`; the test sees one `SCRIPT_CALL` with "move", the
     two paths and the one word, answers `done = 2`, and the script gets `true, { done = 2 }`. A file name
     `a; delete b {x}.txt` stays one path. A call during `dry_run` is the same call (the UI decides).
   - `conqueror.items` with a non-Latin name (for example `Привет 世界.txt` in a `%TEMP%` fixture) has the right
     `name`, `stem`, `ext` and `size`.
   - The log: `print` and `conqueror.log` give the lines; line 101 is dropped.
   - `script_free` while the script waits for a call ends at once and does not leak. 50 starts and frees in a loop
     leave no thread (count the threads of the process before and after) and no leak under the Debug CRT leak
     check.
   - Delete the fixture folders at the end.

Checks: build; `ctest` all green in Release, and `test_script` in Debug too (`--config Debug`).

### Step 3 (hard): the engine and the rule model (scripts, review, version, leftovers b, c and e)

Files: `src/rules.c`, `src/rules.h`, `src/rules_engine.c`, `src/rules_engine.h`, `tests/test_rules.c`.

1. rules.c and rules.h: remove the script runner gate; check the script name (2.2); `changes_files` for script
   actions; update the header comments.
2. rules_engine.c: `.lua` files in the reload, their review state and rows, `RuleFileInfo.script`,
   `rules_import` for `.lua`, `rules_arrived`, `rules_in_folder`, the missing script message, the version of 2.3
   (`rules_version`, the `EngSet` array, `rules_needs_dry_run`, `rules_accept` with a version),
   `rules_script_read`.
3. Leftover (b): the kept bytes, `stale`, the return value -1, and removal only when the listing does not have the
   file.
4. Leftover (c): `GIVE_UP_MS` before the ready check, the `missed` row, `rules_engine_set_give_up_ms`.
5. Leftover (e): `rules_join_queued`.
6. Tests in `test_rules.c` (`CONQUEROR_STATE_DIR` and `CONQUEROR_RULES_DIR` under `%TEMP%`):
   - Change line 410: `script: sort.lua` parses now; `script: ..\x.lua`, `script: a\b.lua` and `script: x.txt`
     give the name error.
   - A new `.lua` file needs review; one with a `Zone.Identifier` (ZoneId=3) is `internet`; `rules_import` of a
     `.lua` needs review; a rule with a script that needs review is `NEEDS_REVIEW`; a rule with a missing script
     is `OFF` with the message.
   - The version: an edit of the script changes `rules_version` and `rules_needs_dry_run` is true again;
     `rules_accept` with an old version returns false; a rule without scripts keeps its old accepted hash.
   - `rules_script_read` returns NULL for a script that changed after the reload, and the bytes when it did not.
   - `rules_arrived(RULE_SRC_ARCHIVE)`: a reviewed `local` script that is replaced needs review after the reload; an
     unchanged file stays reviewed.
   - (b): open a rules file with no sharing (`plat_file_open` with no share flags) from the test, reload: the rules
     of the file stay, its row stays, `stale` is true and the return is -1; close the handle, reload: `stale` is
     false. Delete a file: its row goes away.
   - (c): give-up 500 ms; a file that the test writes each 100 ms for 2 s gives no run and one `missed` row.
   - (e): three queued folder runs of the same rule join into one run with no duplicate path; a hotkey run stays
     in the queue; with `max_items` 2, the third item is counted in `missed`.

Checks: build; `ctest` all green in Release and Debug.

### Step 4 (normal): the leftovers in the UI (a, d, e)

Files: `src/ui_commands.c`, `src/ui_commands.h`, `src/ui_transfer.c`, `src/ui_ops.c`, `src/ui_rules.c`,
`src/ui_rules.h`, `src/ui_cmdline.c`.

1. (a): the `UiNote` functions and the notes of the table in 2.6; `step_run` and `finish` use them.
2. (d): `ui_rules_names` and the rows in `ui_cmdline.c`.
3. (e): the call of `rules_join_queued` in `ST_ASK`, then `plan_build` and `dry_build` again.

Checks: build; `ctest` all green. Live checks of these three come in step 6.

### Step 5 (hard): scripts in the app

Files: `src/ui_rules.c`, `src/ui_rules.h`, `src/ui_arc.c`, `src/main.c` (only if the shutdown order needs a
change).

1. The script step, `ST_DRY`, the answer of calls through the `Step` code, the watchdog, and the log items of 2.5.
2. `rules_accept` with the version that the sheet showed; `same_version` with versions.
3. The "Scripts" group of the Rules sheet, the review sheet for `.lua` files, the new notice text, with `.a11y`
   names.
4. `ui_arc.c`: `rules_arrived(RULE_SRC_ARCHIVE)` when an extraction or a drag out of an archive ends in the rules
   folder.
5. Shutdown: `script_free` before `rules_engine_stop`.

Checks: build; `ctest` all green. Bare captures of the dry run sheet with script lines, the Rules sheet with the
Scripts group, and the review sheet with a `.lua` file, in Liquid dark and Normal light.

### Step 6 (normal): documents and live checks

Files: `docs/notes/rules.md`, `README.md` (the Automation section), the work log, the task list.

1. `docs/notes/rules.md`: a "Lua scripts" section: where scripts are, the `conqueror` API, the limits, the
   sandbox, review and version, the dry run of a script; the new run log texts; remove "until the Lua task is
   done". README.md: one or two sentences.
2. Live checks. Start `build-m11-lua\Release\Conqueror.exe` with `CONQUEROR_STATE_DIR` and `CONQUEROR_RULES_DIR`
   pointed at new folders under `%TEMP%`, and work only in a fixture folder under `%TEMP%`. Use real key presses
   and clicks. Close each test window by its process id at the end.
   - A hotkey rule with no `in` folder (`hotkey: Ctrl+Alt+Shift+F24`, `:move {file} <fixture>\out`): select two
     files, send the hotkey (`keybd_event` or `SendInput` from a script). The dry run shows the two files; Run moves
     them; Ctrl+Z moves them back.
   - A folder rule with `:move {file} <fixture>\sorted\{ext}` and `:tab new {dir}`: copy `a.pdf` and `b.txt` into
     the watched folder. They go to `sorted\pdf` and `sorted\txt`, and one new tab opens.
   - (e): copy three files one at a time while the dry run sheet is open. The sheet shows all three; one run, one
     run log row.
   - (a): a rule that moves a folder into itself. The run log says failed, with "A folder can't go inside itself."
   - (b): open a rules file with no sharing from a PowerShell script (`[IO.File]::Open(..., 'Open', 'Read',
     'None')`), then `:rules reload`. The rules stay, and the Rules sheet shows "Conqueror can't read this file
     now." Close the handle; the text goes away after the next reload.
   - (d): type `:run so` and see the rule names; Tab completes; nothing runs before Enter.
   - An internet rules file: make it with `Set-Content -Stream Zone.Identifier` (ZoneId=3), open the review
     sheet, change the file in a text editor, then choose Turn on. The toast "The file changed. Review it again."
     shows, and the file stays off.
   - A Lua script: `sort.lua` that moves `*.log` items with `conqueror.move` and logs a line, on a context rule.
     The new script needs review; after Turn on, the dry run lists the moves; Run moves them; the run log has the
     log line. Edit the script: the dry run shows again. A `while true do end` script: the window stays live
     (measure the frame times while it runs), and the run log says "The script ran too long." A script with the
     Mark of the Web needs review.
   - Navigation: an empty folder, a nested folder, an invalid path, Back and Up.
   - A short recording with real interactions of the script review, the dry run and the run log.
3. The work log entry (STE): what changed, what was checked, what is open. The task list: mark the Lua task `[x]`. Read
   both files again just before each edit.

Checks: build; `ctest` all green; the live checks above pass; the recording and the captures are not in the
repository.

## 4. Risks

### Security

- A script is code from another person. Guards: the review sheet shows its text before it can run; each new file,
  each file with the Mark of the Web, each imported file and each file that an extraction replaced needs review;
  the run uses the bytes whose hash was checked (`rules_script_read`), not the file a second time.
- The sandbox: no io, os, package or debug code in the program; no `dofile`, `loadfile`, `require` or
  `string.dump`; `load` is text only. A script changes files only through `CMD_IN_RULES` commands, with the same
  checks as a rule (no permanent delete, no `{clip}`, no new words from file names).
- A denial of service: the instruction, time, memory, call and pattern limits; the watchdog and the abandoned
  thread when a C call does not end. An abandoned thread uses a CPU until the C call ends; the pattern limit makes
  this short. Write it in "Open" if a check shows a long case.
- `rules_import` gives an imported file a free name (`sort (2).lua`). A rule in an imported rules file can then
  name the user's own reviewed `sort.lua`. The imported rules file itself needs review, so the user sees the name.

### Data loss

- A script moves or deletes files with no person at the machine. Guards: the dry run of the script before the first
  run and after each edit of the rule or the script; the Recycle Bin only; Undo for moves and copies; the run log
  with each item. The real run can be different from the dry run, and the sheet says so.
- Leftover (a) makes a failed step visible: it is not "done" in the run log.
- Leftover (b): a locked file no longer removes its rules and its review row. A file that the listing does not
  have is still removed.

### Threading

- Each `lua_State` is used only by its script thread. The script thread never calls Bare, the command registry
  (`cmd_parse` uses static buffers), or the database. The UI thread does the command calls.
- The call channel holds one call at a time under a `PlatLock`. `script_free` cancels, waits 2 s at most, and the
  last reference frees the state. At shutdown, an abandoned thread can still run; the process exit ends it. It
  holds no database handle and no file handle for writing.
- Lua errors use `longjmp`: no C memory or lock is held across a Lua call that can raise an error.
- The engine changes (version array, kept bytes, join) are under `S.lock`, as the other state.

### Work with other sessions

- `CMakeLists.txt`, `THIRD_PARTIES.md`, `cmake/packaging.cmake`, `src/ui_commands.c`, `src/ui_cmdline.c`,
  the work log and the task list change in other sessions too. Read again before each edit. When the build fails in a
  file that this task does not touch, wait one minute and build again, five times at most, and report it.

## 5. Parts that need the owner at the machine

- A Narrator check, by ear, of the review sheet with a `.lua` file, the Scripts group of the Rules sheet, and the
  dry run sheet with script lines.
