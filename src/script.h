/* script.h: the Lua script runtime for rules (docs/plans/m11-lua-scripts.md, 2.4). No Bare, no Win32.
 *
 * Each run has its own lua_State on its own thread (the script thread). The script thread never calls Bare, the
 * command registry or the database. A command call of the script (conqueror.run and the wrappers of the prelude)
 * goes to the owner (the UI thread) through a call channel: the script thread posts one call, calls `wake`, and
 * waits. The owner reads the call with script_poll and answers it with script_answer.
 *
 * The sandbox: only the base, coroutine, string, table, math and utf8 libraries. dofile, loadfile, require,
 * collectgarbage and string.dump are nil. print is conqueror.log. load is text only. pcall and xpcall cannot
 * catch a stop (instructions, time, memory, command calls or cancel). The pattern functions refuse a subject of
 * more than 1 MB. setmetatable refuses a metatable with __gc (Lua runs __gc with no hooks). Warnings go to the log.
 *
 * The API in Lua (one global table, conqueror):
 *   conqueror.items      { { path, name, stem, ext, dir, is_dir, size, modified, created }, ... }
 *                        times are seconds since 1970 (UTC), size is in bytes; size and the times are nil when
 *                        the item cannot be read
 *   conqueror.rule, conqueror.trigger, conqueror.peer, conqueror.url   (text or nil)
 *   conqueror.dry_run    true while the dry run sheet is made
 *   ok, res = conqueror.run(command, items, ...)
 *                        command: "move", "tab new"; items: nil, a full path, an item table or a list of them;
 *                        ...: the other words, one word each. res: { done, failed, skipped, message }
 *   conqueror.move(items, folder)  conqueror.copy(items, folder)  conqueror.delete(items)
 *   conqueror.notify(text)         conqueror.open_tab(folder)
 *   conqueror.log(...)   (also print(...)): one log line for each line of the text
 *   conqueror.info(path) { is_dir, size, modified, created } or nil
 *   conqueror.list(folder)  { { name, path, is_dir, size, modified }, ... } (5000 entries at most), or nil
 *   conqueror.now()      seconds since 1970
 *   conqueror.date(seconds)  { year, month, day, hour, min, sec, wday } in local time (wday 1 is Sunday, as os.date)
 *   conqueror.read(path [, max])  the first bytes of a file (1 MB at most) as a string, or nil
 *   conqueror.put(key, value)  one result pair for the owner (plugins, docs/plans/m14-workspaces.md 3.3); value is
 *                        made text as tostring does
 */
#ifndef CONQUEROR_SCRIPT_H
#define CONQUEROR_SCRIPT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "cmd.h"   /* CMD_MAX_ARGS */

#define SCRIPT_LOG_LINES   100            /* more lines are dropped */
#define SCRIPT_LOG_BYTES   200            /* a longer line is cut */
#define SCRIPT_LIST_MAX    5000           /* conqueror.list stops after this many entries */
#define SCRIPT_FILE_MAX    (256 * 1024)   /* "The script file is too big." */
#define SCRIPT_PATTERN_MAX (1024 * 1024)  /* the longest subject of string.find, match, gmatch and gsub */
#define SCRIPT_CALL_ITEMS  5000           /* the most items in one command call */
#define SCRIPT_OVERDUE_MS  2000           /* script_overdue: this much over the time limit */
#define SCRIPT_READ_MAX    (1024 * 1024)  /* conqueror.read: bytes */
#define SCRIPT_PUT_MAX     5000           /* conqueror.put: pairs */
#define SCRIPT_PUT_KEY     4096           /* bytes of a key */
#define SCRIPT_PUT_BYTES   (1024 * 1024)  /* bytes of all keys and values */

/* The limits of one run. A field that is 0 gets its default: 200 000 000 instructions, 10 000 ms of script time
 * (the time that the script waits for a command call is not counted), 64 MB of memory, 1000 command calls. */
typedef struct ScriptLimits { uint64_t instructions; uint32_t time_ms, memory_mb, calls; } ScriptLimits;
void script_default_limits(ScriptLimits *out);

typedef struct ScriptStart {
    const char *name;                 /* "sort.lua", for the messages */
    const char *text; size_t len;     /* the reviewed bytes (copied) */
    const char *rule, *trigger, *peer, *url;   /* UTF-8, or NULL (copied) */
    const char *const *paths; int npaths;      /* the items of the run: full paths in UTF-8 (copied) */
    bool dry_run;
    bool no_commands;                 /* conqueror.run gives false at once (plugin columns, previewers, sidebar) */
    ScriptLimits limits;
    void (*wake)(void *ctx); void *ctx;   /* called from the script thread when a call waits or the script ends.
                                           * It must not call script_free. It is never called after script_free. */
} ScriptStart;

/* A command call that waits for the owner. The text is UTF-8 and the script owns it: it stays valid until
 * script_answer or script_free. Each path is a full path after path_normalize. A word is never parsed again: the
 * owner gives each word to the command as one word. */
typedef struct ScriptCall {
    char command[64];                 /* "move", "tab new" */
    int argc; const char *argv[CMD_MAX_ARGS];
    int npaths; const char *const *paths;
} ScriptCall;

/* The answer to a call. ok false: the call was refused (for example "This command can't run in a script."). The
 * script gets `ok, { done, failed, skipped, message }`; a refused call does not raise an error. */
typedef struct ScriptAnswer { bool ok; int done, failed, skipped; char message[256]; } ScriptAnswer;

typedef enum ScriptState { SCRIPT_RUNNING, SCRIPT_CALL, SCRIPT_DONE, SCRIPT_FAILED } ScriptState;

typedef struct Script Script;

/* Starts a run on a new thread. NULL when the thread cannot start (or s->text is NULL). */
Script     *script_start(const ScriptStart *s);
/* The state now. SCRIPT_CALL: *call is the call (call may be NULL); answer it with script_answer. */
ScriptState script_poll(Script *s, const ScriptCall **call);
/* Answers the call that waits. Nothing happens when no call waits. */
void        script_answer(Script *s, const ScriptAnswer *a);
/* The watchdog: true when the script runs (not in a call) and its script time is over the limit by
 * SCRIPT_OVERDUE_MS. The hook did not stop it, so it is in a long C call. Call script_free then. */
bool        script_overdue(Script *s);
/* Asks the script to stop. A call that waits ends at once. The run ends SCRIPT_FAILED, "The script was stopped." */
void        script_cancel(Script *s);
/* The log lines (print, conqueror.log, warnings) up to now, cap at most. Valid until script_free. */
int         script_log(Script *s, const char **lines, int cap);
/* The pairs of conqueror.put, after the script ended (SCRIPT_DONE or SCRIPT_FAILED): pair i in *key and *value
 * (valid until script_free). Returns the number of pairs; 0 while the script runs. */
int         script_output(Script *s, int i, const char **key, const char **value);
/* The error of SCRIPT_FAILED, "" else. Valid until script_free. */
const char *script_error(Script *s);
/* Cancels, waits 2 s at most (a short time when script_overdue is true), and then abandons the thread: the thread
 * frees the run when its C call ends and the hook stops it. NULL does nothing. */
void        script_free(Script *s);

#endif
