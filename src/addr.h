/* addr.h: what the address bar does with its text (PRODUCT_SPEC "Address bar
 * and command prompt").
 *
 * addr_classify only looks: it resolves paths and programs but never runs
 * anything, so the UI calls it on every keystroke to show what Enter will do.
 * addr_build turns a result into the exact program, command line and working
 * folder; addr_run starts it. Typing, arrows, pasting and history only ever
 * call addr_classify. */
#ifndef SPLORER_ADDR_H
#define SPLORER_ADDR_H

#include <stdbool.h>
#include <wchar.h>

#define ADDR_MAX 4096

typedef enum AddrKind {
    ADDR_EMPTY = 0,
    ADDR_FOLDER,        /* an existing folder: navigate */
    ADDR_FILE,          /* an existing file: open with its association */
    ADDR_CMD,           /* "cmd" / "cmd.exe": an interactive Command Prompt here */
    ADDR_CMD_TAIL,      /* "cmd /k dir": the tail goes to cmd.exe as typed */
    ADDR_CMD_PREFIX,    /* ">git status": an interactive CMD runs the text */
    ADDR_EXEC,          /* "notepad notes.txt": a program found on PATH or App Paths, with arguments */
    ADDR_SHELL,         /* "ms-settings:", "shell:downloads", "https://...": handed to the shell, as Explorer does */
    ADDR_UNRESOLVED,    /* nothing: offer search or CMD, never run */
    ADDR_COMMAND        /* ":copy D:\\x": a Conqueror command (cmd.h); args holds the text after ":". addr_build and
                         * addr_run never start it, and a path or a program with the same name never wins */
} AddrKind;

typedef struct AddrResult {
    AddrKind kind;
    wchar_t path[ADDR_MAX];   /* FOLDER / FILE: the full path; EXEC: the resolved program */
    wchar_t args[ADDR_MAX];   /* EXEC: arguments; CMD_TAIL: the tail after "cmd"; CMD_PREFIX, COMMAND: the command */
    bool script;              /* EXEC: a .bat / .cmd, run through cmd.exe (Windows) */
    bool keep_open;           /* CMD_TAIL: /k (stays) rather than /c (closes) */
    bool looks_like_path;     /* UNRESOLVED: it was a path that doesn't exist */
    bool needs_folder;        /* a command, but the location has no working folder (Home, This PC) */
} AddrResult;

/* cwd: the active pane's folder, or NULL for a virtual location. */
void addr_classify(const wchar_t *text, const wchar_t *cwd, AddrResult *out);

/* The process to start for a command result: application, full command line
 * and working folder. UNC folders go through a cmd launcher that maps the
 * share with pushd and reports a failure. False for results that don't
 * start a process (folders, files, unresolved) or need a folder. */
typedef struct AddrLaunch {
    bool console;             /* in a new console or terminal window */
    wchar_t app[1024];
    wchar_t cmdline[ADDR_MAX * 2 + 1024];
    wchar_t workdir[ADDR_MAX];
} AddrLaunch;
bool addr_build(const AddrResult *r, const wchar_t *cwd, AddrLaunch *out);

/* Runs a result: starts the process, or opens a file through its
 * association. As the signed-in user, in a new console for CMD. On failure
 * writes a message (UTF-16) to err. */
bool addr_run(const AddrResult *r, const wchar_t *cwd, wchar_t *err, int err_cap);

/* Opens a file or folder with the shell's default verb. */
bool addr_open(const wchar_t *path, wchar_t *err, int err_cap);

/* Folder suggestions for what's typed so far: full paths of up to `max`
 * subfolders of the typed parent whose names start with the typed prefix. */
int addr_suggest(const wchar_t *text, const wchar_t *cwd, wchar_t out[][ADDR_MAX], int max);

#endif
