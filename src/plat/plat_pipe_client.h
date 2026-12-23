/* plat_pipe_client.h: the client end of a local service's pipe (Windows: a named pipe with overlapped I/O), and a
 * query of the service manager (see plat_base.h).
 *
 * Each read and write also waits on the connection's cancel event, so plat_pipe_client_cancel from another thread
 * ends a read that waits on a slow server. */
#ifndef CONQUEROR_PLAT_PIPE_CLIENT_H
#define CONQUEROR_PLAT_PIPE_CLIENT_H

#include "plat_base.h"

/* The full name of the local pipe `leaf`, for the functions below and for plat_file_open with PLAT_OPEN_ASYNC. Windows:
 * "\\.\pipe\<leaf>". Linux: a socket in the runtime folder of the user. False when it does not fit. */
enum { PLAT_PIPE_MAX = 128 };   /* a buffer of this size holds each name */
bool plat_pipe_name(const PlatChar *leaf, PlatChar *out, int cap);

typedef struct PlatPipeClient PlatPipeClient;

/* True when a system service with this name is registered (running or not). Asks the service manager only. */
bool plat_service_installed(const PlatChar *name);

/* Connects to the pipe `name`. When the pipe is busy, waits up to wait_ms for it one time. The server cannot act as
 * this user (anonymous impersonation). The pipe's owner must be SYSTEM or the Administrators group, or also the
 * current user when allow_me (tests); else the connection fails closed. NULL on failure, and *err gets the system
 * error, PLAT_ERR_ACCESS_DENIED for an owner that is not trusted, or PLAT_ERR_NOT_ENOUGH_MEMORY. */
PlatPipeClient *plat_pipe_client_open(const PlatChar *name, uint32_t wait_ms, bool allow_me, uint32_t *err);
void            plat_pipe_client_close(PlatPipeClient *c);

/* The server end of a pipe with one client (the picker for the dialogs of other apps, docs/notes/dialog-protocol.md).
 * Only the current user can open it, and not from the network. NULL when the name is in use. Then accept waits for the
 * client (false: no client in ms). plat_pipe_client_io, _cancel and _close work on it. */
PlatPipeClient *plat_pipe_server_new(const PlatChar *name);
bool            plat_pipe_server_accept(PlatPipeClient *c, uint32_t ms);

/* Reads or writes exactly n bytes. Fails when the connection is cancelled, closed or broken. *broken is the
 * caller's flag for the connection: no I/O starts while it is set, and a failure sets it. Returns !*broken. */
bool plat_pipe_client_io(PlatPipeClient *c, void *data, uint32_t n, bool write, bool *broken);
/* Any thread: the I/O that waits now, and each later I/O, fails. */
void plat_pipe_client_cancel(PlatPipeClient *c);
bool plat_pipe_client_cancelled(PlatPipeClient *c);
/* The process id of the server end of the pipe. A client that started the server checks that the pipe is its
 * child's, not a pipe that another process made with the same name. */
bool plat_pipe_client_server_pid(PlatPipeClient *c, uint32_t *pid);
/* True when the pipe is still open and has no bytes to read (a connection that the server did not close). */
bool plat_pipe_client_idle(PlatPipeClient *c);

#endif
