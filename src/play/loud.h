/* loud.h: measures how loud songs without ReplayGain tags are, on a worker with ffmpeg. The results stay in player-loudness.txt. */
#ifndef PLAY_LOUD_H
#define PLAY_LOUD_H

#include <stdbool.h>
#include <stdint.h>

/* The change in dB for this song. False: not known yet, and the worker measures it (soon: before other songs). For the window thread. */
bool loud_of(const char *path, uint64_t size, uint64_t written, bool soon, double *gain);
bool loud_can(void);        /* ffmpeg is there */
void loud_stop(void);

#endif
