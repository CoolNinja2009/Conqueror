/* soundid.h: the names of a song from its sound. ffmpeg (or fpcalc) makes a fingerprint, and AcoustID knows the recording. Only the
 * fingerprint, the length and the keys leave the PC, never a name or a path. Each user connects an AcoustID account: the key is in
 * acoustid.key of the state folder. Without an application key in the build, soundid_on is false and nothing of this shows. */
#ifndef PLAY_SOUNDID_H
#define PLAY_SOUNDID_H

#include <stdbool.h>
#include <stddef.h>
#include <wchar.h>

#include "../acoustid.h"

#define SOUNDID_SHORTEST 30.0     /* seconds: a shorter song gets no fingerprint */

typedef enum SoundAnswer { SOUND_FOUND, SOUND_NOTHING, SOUND_OFFLINE, SOUND_NEEDS_USER } SoundAnswer;

bool soundid_on(void);            /* the build has a key, and the user allows searches */
/* On a worker. stop can be NULL. */
bool soundid_can(bool (*stop)(void *ctx), void *ctx);      /* a program for the fingerprint is there. It asks ffmpeg one time */
bool soundid_print(const wchar_t *path, char *out, size_t cap, bool (*stop)(void *ctx), void *ctx);
/* title: a usable title that the file has, or "". */
SoundAnswer soundid_ask(const wchar_t *path, double length, const char *title, AidFound *out, bool (*stop)(void *ctx), void *ctx);

/* The connection of the user, for the window. */
typedef enum LinkState { LINK_NONE, LINK_ASKS, LINK_WAITS, LINK_DONE, LINK_DECLINED, LINK_EXPIRED, LINK_FAILED } LinkState;
void      soundid_connect(void);
LinkState soundid_link(char code[24]);     /* code: for LINK_WAITS */
void      soundid_open_page(void);         /* the page of AcoustID for the code */
void      soundid_connect_stop(void);      /* ends the wait. The user can still accept later: the next search looks */

#endif
