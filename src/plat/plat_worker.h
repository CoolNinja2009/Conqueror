/* plat_worker.h: a helper process (the archive worker ConquerorArc.exe) that talks to Conqueror through two
 * private pipe ends (see plat_base.h). The host makes the pipes with plat_pipe (no end inheritable), names the
 * child's two ends on the command line with plat_worker_pipe_id, and starts the helper with plat_worker_start. The
 * helper opens its two ends again with plat_worker_pipe_open. */
#ifndef CONQUEROR_PLAT_WORKER_H
#define CONQUEROR_PLAT_WORKER_H

#include "plat_base.h"
#include "plat_file.h"
#include "plat_proc.h"

/* The number that names a pipe end in the child process (Windows: the handle value). 0 for NULL. */
uint64_t plat_worker_pipe_id(PlatFile *child_end);

/* In the helper: the pipe end that the host named with id. NULL when id names no end. */
PlatFile *plat_worker_pipe_open(uint64_t id);

/* Starts exe with cmdline (the call can change the text). The child gets child_in and child_out and no other
 * handle of this process, and it has no window. It runs in a job that ends it when plat_proc_free runs, when
 * Conqueror ends, and when it has an unhandled exception. plat_proc_kill ends the job. The caller keeps
 * child_in and child_out, and closes them after the start. NULL and the last error on failure (no process
 * then runs). */
PlatProc *plat_worker_start(const PlatChar *exe, PlatChar *cmdline, PlatFile *child_in, PlatFile *child_out);

/* In a helper that reads files from outside: this process can not use more memory than this (bytes) from now on, and on
 * Windows it can not start a process. An allocation above the limit fails. False when the limit could not be set. */
bool plat_worker_limit(uint64_t memory);

#endif
