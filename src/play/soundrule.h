/* soundrule.h: the rules of the sound: the equalizer and its presets, the loudness of a song, and the fade between two songs. Pure. */
#ifndef PLAY_SOUNDRULE_H
#define PLAY_SOUNDRULE_H

#include <stdbool.h>
#include <stddef.h>

#define EQ_BANDS 10
#define EQ_MAX 12.0f
extern const int eq_hz[EQ_BANDS];
typedef struct EqPreset { const char *key, *name; float gain[EQ_BANDS]; } EqPreset;
extern const EqPreset eq_presets[];
extern const int eq_preset_count;

bool  eq_flat(const float gain[EQ_BANDS]);
/* The volume before the bands, so that the highest one never clips: 0 or below. */
float eq_pregain(const float gain[EQ_BANDS]);
/* The filter of mpv: "lavfi=[volume@pre=volume=-6.0dB,equalizer@b0=...]". */
void  eq_filter(const float gain[EQ_BANDS], char *out, size_t cap);
/* The index of the preset with these gains, -1: none. */
int   eq_find(const float gain[EQ_BANDS]);
/* "1.0 0 -2.5 ..." both ways. False: it is no such text. */
void  eq_text(const float gain[EQ_BANDS], char *out, size_t cap);
bool  eq_read(const char *text, float gain[EQ_BANDS]);

/* The loudness in the report of ffmpeg's ebur128: LUFS and the true peak in dB. False: silence, or no report. */
bool   loud_read(const char *report, double *lufs, double *peak);
/* The change in dB that brings a song to -18 LUFS (the level of ReplayGain 2) without a clip. */
double loud_gain(double lufs, double peak);

typedef struct FadeSong { const char *artist, *album, *album_artist; int disc, track; double length; } FadeSong;
/* The seconds of the fade between two songs, 0: none. Songs that follow each other on an album play without a fade, and so do short ones. */
double fade_seconds(double wanted, const FadeSong *out, const FadeSong *in);
/* Equal power: the two gains in dB at part (0 to 1) of the fade. */
void   fade_gains(double part, double *out_db, double *in_db);
/* The gain in dB of the last seconds before the sleep timer pauses. */
double sleep_gain(double left, double fade);

#endif
