#ifndef CONQUEROR_POSTERS_H
#define CONQUEROR_POSTERS_H

#include <stdbool.h>
#include <stdint.h>
#include <wchar.h>

void posters_start(void (*wake)(void));
void posters_frame(void);
void posters_clear(void);
void posters_stop(void);
/* Request a poster after the Windows thumbnail and Bare's decoder have both failed. */
bool posters_request(const wchar_t *video, uint64_t size, uint64_t mtime, uint32_t attrs, wchar_t *out, int cap);

#endif
