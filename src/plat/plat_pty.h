/* plat_pty.h: a program in a pseudo console (see plat_base.h). Windows: ConPTY (CreatePseudoConsole, Windows 10
 * 1809 and later). The terminal pane (ui_term.c) uses it.
 *
 * Threads: one thread calls plat_pty_read in a loop (the output must be read all the time, or the program stops
 * when the pipe is full). Another thread can call plat_pty_write, plat_pty_resize, plat_pty_exited and
 * plat_pty_close at the same time. */
#ifndef CONQUEROR_PLAT_PTY_H
#define CONQUEROR_PLAT_PTY_H

#include "plat_base.h"

typedef struct PlatPty PlatPty;

/* True when this system has pseudo consoles. */
bool plat_pty_supported(void);

/* Starts cmdline (Windows quoting) in a pseudo console of cols x rows, in folder cwd (NULL: this process's
 * folder). The program and the programs it starts run in a job that ends with plat_pty_close. NULL and the last
 * error on failure. */
PlatPty *plat_pty_start(const PlatChar *cmdline, const PlatChar *cwd, int cols, int rows);
/* Blocks until output comes. Returns the bytes read (VT text in UTF-8), 0 when the console closed, -1 on error. */
int      plat_pty_read(PlatPty *p, void *buf, int cap);
/* Sends input (UTF-8 text and VT keys) to the program. */
bool     plat_pty_write(PlatPty *p, const void *data, int n);
bool     plat_pty_resize(PlatPty *p, int cols, int rows);
/* True when the program ended; code (can be NULL) gets its exit code. */
bool     plat_pty_exited(PlatPty *p, uint32_t *code);
/* The program's process id. */
uint32_t plat_pty_pid(PlatPty *p);
/* Ends the program and its children and closes the console. plat_pty_read then returns 0. Call it once, from a
 * thread that does not read. */
void     plat_pty_close(PlatPty *p);
/* Frees the object, after plat_pty_close and after the reading thread ended. */
void     plat_pty_free(PlatPty *p);

#endif
