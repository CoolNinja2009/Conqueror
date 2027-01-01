/* vis_swarm.h: Swarm (experiments/swarm/show.h) as a style of the visualiser. vis.c calls it. Its settings, presets and shapes are in the folder "Swarm"
 * of the state folder, which the test program uses too. */
#ifndef PLAY_VIS_SWARM_H
#define PLAY_VIS_SWARM_H

#include <stdbool.h>
#include <stdint.h>

#include "bare.h"
#include "../plat/plat.h"

#ifdef CONQUEROR_SWARM
#include "../../experiments/swarm/show.h"
typedef ShowCopy VisSwarmCopy;
static inline bool vis_swarm_built(void) { return true; }
/* The export: the player makes the copy, and the hidden renderer starts from it. */
bool vis_swarm_copy(VisSwarmCopy *out);
void vis_swarm_video(const VisSwarmCopy *in, const PlatChar *file, int stream);
bool vis_swarm_waits(void);          /* the map of the song is not complete: draw no frame */
bool vis_swarm_video_draw(BareVec2 size, float dt, double t, const float *samples);
void vis_swarm_free(void);           /* also when the user selects another style */
void vis_swarm_song(const PlatChar *file, int stream, const char *title);   /* file NULL: a stream. It starts Swarm */
bool vis_swarm_has_song(void);       /* Swarm runs */
void vis_swarm_cover(BareImage cover, const uint8_t *rgba, int w, int h, int id);
void vis_swarm_draw(BareVec2 size, float dt, double t, bool paused, const float *samples);
void vis_swarm_panels(BareVec2 size, float top, float bottom, float side);
bool vis_swarm_moves(void);
bool vis_swarm_mouse(bool left, bool right);
bool vis_swarm_hovered(void), vis_swarm_typing(void), vis_swarm_has_keys(void), vis_swarm_has_panel(void);
void vis_swarm_command(const char *word);
bool vis_swarm_drop(const char *path);
#else
typedef char VisSwarmCopy;
static inline bool vis_swarm_built(void) { return false; }
static inline bool vis_swarm_copy(VisSwarmCopy *out) { (void)out; return false; }
static inline void vis_swarm_video(const VisSwarmCopy *in, const PlatChar *file, int stream) { (void)in, (void)file, (void)stream; }
static inline bool vis_swarm_waits(void) { return false; }
static inline bool vis_swarm_video_draw(BareVec2 size, float dt, double t, const float *samples) { (void)size, (void)dt, (void)t, (void)samples; return false; }
static inline void vis_swarm_free(void) {}
static inline void vis_swarm_song(const PlatChar *file, int stream, const char *title) { (void)file, (void)stream, (void)title; }
static inline bool vis_swarm_has_song(void) { return false; }
static inline void vis_swarm_cover(BareImage cover, const uint8_t *rgba, int w, int h, int id) { (void)cover, (void)rgba, (void)w, (void)h, (void)id; }
static inline void vis_swarm_draw(BareVec2 size, float dt, double t, bool paused, const float *samples) { (void)size, (void)dt, (void)t, (void)paused, (void)samples; }
static inline void vis_swarm_panels(BareVec2 size, float top, float bottom, float side) { (void)size, (void)top, (void)bottom, (void)side; }
static inline bool vis_swarm_moves(void) { return false; }
static inline bool vis_swarm_mouse(bool left, bool right) { (void)left, (void)right; return false; }
static inline bool vis_swarm_hovered(void) { return false; }
static inline bool vis_swarm_typing(void) { return false; }
static inline bool vis_swarm_has_keys(void) { return false; }
static inline bool vis_swarm_has_panel(void) { return false; }
static inline void vis_swarm_command(const char *word) { (void)word; }
static inline bool vis_swarm_drop(const char *path) { (void)path; return false; }
#endif

#endif
