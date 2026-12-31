/* posters.h: pictures of files that Bare and the system cannot show, on workers. ConquerorDoc makes them (doc_pic.c), or ffmpeg. They
 * are kept in the folder "posters" of the state folder. */
#ifndef CONQUEROR_POSTERS_H
#define CONQUEROR_POSTERS_H

#include <stdbool.h>
#include <stdint.h>
#include <wchar.h>

typedef enum PosterState { POSTER_WAIT, POSTER_READY, POSTER_NONE } PosterState;

void posters_start(void (*wake)(void));
void posters_frame(void);
void posters_clear(void);
void posters_new_tools(void);       /* ffmpeg is there now: files without a picture get another try */
void posters_stop(void);
/* The picture of a video or of a file of pics.h. POSTER_READY: its path is in out. POSTER_NONE: there is no picture. Ask again in each
 * frame while it waits. */
PosterState posters_get(const wchar_t *path, uint64_t size, uint64_t mtime, uint32_t attrs, wchar_t *out, int cap);
/* The same, without a new job: is it known that the file has no picture? */
bool posters_failed(const wchar_t *path, uint64_t size, uint64_t mtime);

#endif
