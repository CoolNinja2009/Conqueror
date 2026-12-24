/* disks_sess.h: one line of JSON after the other, to and from the side that works on the disks. disks_job.c (changes) and disks_read.c
 * (reads) use it. The other side is a session of the platform layer, a program on its standard input and output, or a channel of
 * the shared session (disks_read.c). */
#ifndef CONQUEROR_DISKS_SESS_H
#define CONQUEROR_DISKS_SESS_H

#include <stdbool.h>
#include <stdint.h>
#include <wchar.h>

/* One answer and one request, with their ends. A saved partition table is one answer: 70 KB for a usual GPT, 512 KB at most. */
enum { DISK_LINE_CAP = 1 << 20, DISK_ASK_CAP = 65536 };
enum { RECV_LINE = 1, RECV_NONE = 0, RECV_END = -1, RECV_BROKEN = -2 };

typedef struct DiskSess DiskSess;
/* The side that changes disks. It can show the question for administrator rights, so it blocks. NULL and *err. */
DiskSess *disk_sess_changes(void *owner, int ids, uint32_t *err);     /* ids: of disk_shared_ids, or 0 */
/* A program with its arguments. args can be NULL. */
DiskSess *disk_sess_program(const wchar_t *exe, const wchar_t *args, uint32_t *err);
bool disk_sess_send(DiskSess *s, const char *line);
/* The next line, without its end, in line[DISK_LINE_CAP + 1]. One thread at a time. */
int disk_sess_receive(DiskSess *s, char *line, uint32_t ms);
/* Never a kill: the end of the input stops the other side at a safe place. */
void disk_sess_close(DiskSess *s);
uint32_t disk_sess_exit(DiskSess *s);         /* the exit code of a program that ended, or 0 */

/* disks_read.c: the session that all sheets and reads of the Disks view share, so there is one question for administrator rights.
 * A channel is one user of it. NULL and *err as above. */
typedef struct DiskChannel DiskChannel;
bool disk_shared(void);                       /* this system has one session for reads and changes, and the view is open */
int disk_shared_ids(void);                    /* the first of 100,000 request numbers that no other user of the session has */
DiskChannel *disk_channel_open(void *owner, int ids, uint32_t *err);
bool disk_channel_send(DiskChannel *c, const char *line);
int disk_channel_receive(DiskChannel *c, char *line, uint32_t ms);
void disk_channel_close(DiskChannel *c);

/* A session of the platform layer without the shared one (disks_sess.c, for disks_read.c). */
DiskSess *disk_sess_plat(void *owner, uint32_t *err);

#endif
