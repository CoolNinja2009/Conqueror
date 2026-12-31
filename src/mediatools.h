/* mediatools.h: ffmpeg and libmpv of this copy, for Conqueror and its player: who downloads, and what the user reads about it. The work is
 * in mediaget.h, and the words are in docs/notes/about-wording.md. Only a copy that setup installed downloads something. */
#ifndef CONQUEROR_MEDIATOOLS_H
#define CONQUEROR_MEDIATOOLS_H

#include <stdbool.h>
#include <wchar.h>

bool media_tools_installed(void);           /* setup put this copy here */
void media_tools_init(void (*wake)(void));  /* it starts nothing */
bool media_tools_here(void);                /* this copy downloads its tools (after media_tools_init) */
void media_tools_start(bool asked);
void media_tools_use_file(const wchar_t *path);
void media_tools_quit(void);
/* True one time after each end of a run that got the tools: a program that did not find them can look again. */
bool media_tools_arrived(void);

/* The state as text. The result is the button for the user, NULL for none. *file: a package from a different PC helps now. */
const char *media_tools_text(char *out, int cap, bool *file);
/* "Conqueror gets its video tools now. Downloading ..." while they are not all there. False: they are, or this copy has no download.
 * player: only what Conqueror Player needs, so also false when setup did not install it. */
bool media_tools_waiting(bool player, char *out, int cap);
bool media_tools_failed(void);              /* the last run ended without all tools, and only the user can start the next one */
int media_tools_run(void);                  /* --get-media: 0 when all tools are there, also for a copy without a download */

#endif
