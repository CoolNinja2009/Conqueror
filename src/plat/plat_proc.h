/* plat_proc.h: processes, pipes, loaded libraries, the environment and system settings (see plat_base.h). */
#ifndef CONQUEROR_PLAT_PROC_H
#define CONQUEROR_PLAT_PROC_H

#include "plat_base.h"
#include "plat_file.h"

/* ---- processes ------------------------------------------------------------------------------------------------- */

typedef struct PlatProc PlatProc;   /* can be waited for (plat_sync.h): ready when the process ended */

enum {
    PLAT_PROC_NO_WINDOW     = 1u << 0,   /* a console program without a console window */
    PLAT_PROC_NEW_CONSOLE   = 1u << 1,   /* a console program in a new console window */
    PLAT_PROC_LOW_PRIORITY  = 1u << 2,   /* below normal priority */
    PLAT_PROC_KILL_ON_CLOSE = 1u << 3,   /* the process (and its children) end when plat_proc_free runs, or when
                                            Conqueror ends (Windows: a job object) */
    PLAT_PROC_SUSPENDED     = 1u << 4,   /* starts stopped; plat_proc_resume starts it */
    PLAT_PROC_INHERIT       = 1u << 5,   /* the child gets the std handles given in the spec */
    PLAT_PROC_UNICODE_ENV   = 1u << 6,   /* env is a UTF-16 block */
};

typedef struct PlatProcSpec {
    const PlatChar *exe;         /* the program; NULL: the first word of cmdline, found as the system does */
    PlatChar       *cmdline;     /* the whole command line (Windows quoting: util.h win_arg_append). The call can
                                    change the text, as CreateProcessW can. */
    const PlatChar *cwd;         /* NULL: this process's current folder */
    const void     *env;         /* an environment block, NULL: this process's environment */
    uint32_t        flags;
    PlatFile       *std_in, *std_out, *std_err;   /* with PLAT_PROC_INHERIT: the child's ends (made inheritable) */
    PlatFile       *keep;        /* Windows only: one more handle that stays open until the child ends, also when this process ends
                                    first. The child does not know it. NULL: none */
} PlatProcSpec;

/* NULL and the last error on failure. */
PlatProc *plat_proc_start(const PlatProcSpec *spec);
void      plat_proc_resume(PlatProc *p);
/* False while it runs. */
bool      plat_proc_exit_code(PlatProc *p, uint32_t *code);
void      plat_proc_kill(PlatProc *p, uint32_t code);
/* Ends the process and all processes that it started: the job object when the process has one, then a walk of
 * the child processes by process id, the deepest first. A child must have a creation time that is not earlier than
 * the creation time of its parent, so a process that got a reused id is not killed. Returns at once; wait for the
 * process with plat_wait. */
void      plat_proc_kill_tree(PlatProc *p, uint32_t code);
/* The same by process id only (no handle). False when no process has this id, or the process can not be opened. */
bool      plat_proc_kill_tree_id(uint32_t pid, uint32_t code);
uint32_t  plat_proc_id(PlatProc *p);
/* Closes the handle. With PLAT_PROC_KILL_ON_CLOSE this ends the process. */
void      plat_proc_free(PlatProc *p);
#ifdef _WIN32
/* Starts exe with args through the shell (ShellExecuteExW), so a manifest can ask for elevation and a file such as .msc or
 * .vbs starts with its program. True also when the user cancels the UAC prompt. False and the last error on failure. */
bool      plat_proc_shell(const PlatChar *exe, const PlatChar *args, const PlatChar *cwd);
#endif
/* Lets the process with this id bring its window to the front (AllowSetForegroundWindow). */
void      plat_proc_allow_foreground(uint32_t pid);
/* True when the file is a console program: it opens no window of its own (Windows: a PE image whose subsystem is the
 * console). False for a window program, a script or a file that can not be read. */
bool      plat_exe_is_console(const PlatChar *path);

/* An anonymous pipe. inherit_read / inherit_write: that end can go to a child process. */
bool plat_pipe(PlatFile **read_end, PlatFile **write_end, uint32_t size, bool inherit_read, bool inherit_write);
/* Bytes that a pipe has now, without a read. */
bool plat_pipe_available(PlatFile *read_end, uint32_t *bytes);
/* Lets a child process get (or not get) this handle. */
bool plat_file_set_inherit(PlatFile *f, bool inherit);

/* ---- loaded libraries ------------------------------------------------------------------------------------------ */

typedef struct PlatLib PlatLib;
enum {
    PLAT_LIB_DLL_DIR  = 1,   /* the library's own folder for its dependencies (LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR) */
    PLAT_LIB_DEFAULT  = 2,   /* the application folder, System32 and added folders */
    PLAT_LIB_SYSTEM   = 4,   /* System32 only */
};
PlatLib *plat_lib_open(const PlatChar *path, uint32_t flags);
void    *plat_lib_symbol(PlatLib *lib, const char *name);
#ifndef _WIN32
/* True when a library with this name is in the folders of the system. It is not loaded. */
bool     plat_lib_present(const PlatChar *name);
#endif
void     plat_lib_close(PlatLib *lib);
/* Loads libraries from System32 only, unless a call names another folder (SetDefaultDllDirectories). */
void     plat_lib_safe_search(void);

/* ---- the program and its environment ------------------------------------------------------------------------------ */

/* Each function returns the length written (NUL not counted), 0 on failure or when the value is missing. */
int  plat_exe_path(PlatChar *out, int cap);       /* this program's file */
int  plat_temp_dir(PlatChar *out, int cap);       /* with a separator at the end */
int  plat_system_dir(PlatChar *out, int cap);     /* Windows: C:\Windows\System32 */
int  plat_os_dir(PlatChar *out, int cap);         /* Windows: C:\Windows */
int  plat_env_get(const PlatChar *name, PlatChar *out, int cap);
bool plat_env_set(const PlatChar *name, const PlatChar *value);   /* value NULL: remove */
int  plat_env_expand(const PlatChar *text, PlatChar *out, int cap);   /* "%LOCALAPPDATA%\x" */
/* This process's environment block (free with plat_env_block_free). */
PlatChar *plat_env_block(void);
void      plat_env_block_free(PlatChar *block);
/* Finds a program the way the system does: in `dir` when given, else the search path. ext: ".exe" or NULL. */
int  plat_search_path(const PlatChar *dir, const PlatChar *name, const PlatChar *ext, PlatChar *out, int cap);

/* A program of this folder (or below it) runs now. False also when the system does not tell the path of a program. */
bool plat_proc_runs_in(const PlatChar *dir);
/* The same for one program, by its full path. */
bool plat_proc_runs(const PlatChar *exe);
/* As plat_proc_runs, but this process and the spare of plat_spare.h do not count (setup ends the spare by itself).
 * False on systems without setup. */
bool plat_proc_other_runs(const PlatChar *exe);

/* The number of logical processors. */
int  plat_cpu_count(void);

/* The command line as arguments (argv[0] is the program). Free with plat_args_free. */
PlatChar **plat_args(int *argc);
void       plat_args_free(PlatChar **argv);
#ifdef _WIN32
void       plat_args_set(const PlatChar *line);   /* a different command line for plat_args (win/spare.c); line stays the caller's */
#endif

/* ---- system settings (the Windows registry) ---------------------------------------------------------------------- */

typedef enum PlatRegRoot { PLAT_REG_USER, PLAT_REG_MACHINE, PLAT_REG_CLASSES } PlatRegRoot;
/* A string value (value NULL: the key's default value). expand: expand %VARIABLES% in an expandable string. */
bool plat_reg_string(PlatRegRoot root, const PlatChar *key, const PlatChar *value, bool expand, PlatChar *out, int cap);
bool plat_reg_dword(PlatRegRoot root, const PlatChar *key, const PlatChar *value, uint32_t *out);
bool plat_reg_key_exists(PlatRegRoot root, const PlatChar *key);
/* Calls fn for each subkey name of key (stops when fn returns false). */
typedef bool (*PlatRegKeyFn)(const PlatChar *name, void *user);
bool plat_reg_subkeys(PlatRegRoot root, const PlatChar *key, PlatRegKeyFn fn, void *user);
/* Calls fn for each string value of key: its name and its data. */
typedef bool (*PlatRegValueFn)(const PlatChar *name, const PlatChar *data, void *user);
bool plat_reg_values(PlatRegRoot root, const PlatChar *key, PlatRegValueFn fn, void *user);

#endif
