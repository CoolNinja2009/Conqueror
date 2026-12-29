/* sound.h: the equalizer, one loudness for all songs, the fade between songs, the night sound and the sleep timer. */
#ifndef PLAY_SOUND_H
#define PLAY_SOUND_H

#include <stdbool.h>
#include "soundrule.h"

void sound_init(void);
void sound_frame(void);         /* after queue_frame */
void sound_loaded(void);        /* a file started */
void sound_seeked(void);
void sound_close(void);

bool sound_eq_on(void);
void sound_eq_turn(bool on);
const float *sound_eq(void);
void sound_eq_band(int i, float gain);
void sound_eq_preset(int i);

bool sound_level_on(void);      /* all songs with one loudness (music mode) */
void sound_level_turn(bool on);
bool sound_level_now(double *gain);   /* what a measured song gets. False: a tag has it, or it is not known yet */
bool sound_night_on(void);      /* quiet parts louder, loud parts quieter */
void sound_night_turn(bool on);
int  sound_fade(void);          /* seconds, 0: off */
void sound_set_fade(int seconds);
const char *sound_tail_file(void);   /* the file that the second mpv has open, or NULL */
bool sound_fading(void);

enum { SLEEP_OFF = 0, SLEEP_END = -1 };   /* else minutes */
void sound_sleep(int minutes);
int  sound_sleep_kind(void);
double sound_sleep_left(void);  /* seconds; below 0 for SLEEP_OFF and SLEEP_END */
bool sound_sleeps_at_end(void); /* no next item after this one */

#endif
