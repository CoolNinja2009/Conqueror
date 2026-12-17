/* plat_player_ipc.h: what Conqueror needs to start and follow an external player (src/player.c): the client end
 * of the player's IPC pipe, the player's windows, and two checks of program files (see plat_base.h).
 *
 * The pipe is a PlatFile opened with plat_file_open(name, PLAT_OPEN_READ | PLAT_OPEN_WRITE | PLAT_OPEN_ASYNC). Its
 * reads and writes wait on an event of the caller: a manual-reset PlatEvent, one for each pipe. */
#ifndef CONQUEROR_PLAT_PLAYER_IPC_H
#define CONQUEROR_PLAT_PLAYER_IPC_H

#include "plat_base.h"
#include "plat_file.h"
#include "plat_sync.h"

/* The id of the process that serves the pipe that `pipe` is a client end of. False when it is not known. */
bool plat_player_pipe_server(PlatFile *pipe, uint32_t *pid);
/* Waits up to ms for a busy pipe server to have a free instance (Windows: WaitNamedPipeW). */
void plat_player_pipe_wait(const PlatChar *name, uint32_t ms);
/* Writes all n bytes, and waits until the write is complete. */
bool plat_player_pipe_write(PlatFile *pipe, PlatEvent *io, const void *data, uint32_t n);
/* Reads what arrives, up to cap bytes. Waits until data comes or `stop` is set. Returns the bytes read (> 0), 0 when
 * the pipe ended or failed, or -1 when `stop` was set first or the wait failed (the read is then cancelled). */
int  plat_player_pipe_read(PlatFile *pipe, PlatEvent *io, PlatEvent *stop, void *buf, uint32_t cap);

/* Asks each visible top-level window of process pid that has no owner to close, as its close button would. */
void plat_player_close_windows(uint32_t pid);
/* True when path is a 32-bit or 64-bit Windows program (GetBinaryTypeW). */
bool plat_player_is_program(const PlatChar *path);
/* The program that the system opens files of this type with (ext: ".mkv"). False when there is none. */
bool plat_player_open_with(const PlatChar *ext, PlatChar *out, int cap);

#endif
