/* ytcover.h: the cover and the names of a song from YouTube, through yt-dlp (docs/plans/m31-player-covers-names-shuffle.md, parts A0 and A).
 *
 * Only the data of an upload and its thumbnail are read, never the video or the sound. yt-dlp gets no configuration file and no cookies.
 * YouTube makes one upload for each track of an album ("Provided to YouTube by ..."): its thumbnail has the cover in the centre. A song
 * with the ID of its video in its name needs no search. All other songs need an artist, a title and a length that agree.
 *
 * Files in the covers cache folder:
 *   i-<hash of the ID>.txt     the data of an upload, or that there is none (30 days)
 *   y-<hash of the song>.txt   "album <ID>" or "video <ID>": where k-<hash>.jpg comes from. "none <time>": no upload passed (30 days).
 *                              "wrong <ID>": the user said that the cover is wrong, so YouTube is not asked again
 *   y-<...> is about the cover only. The words of a song go to the folder of the caller (ytcover_words)
 *   y-budget.txt, y-pause.txt  the calls of this day, and the time until which YouTube is not asked */
#ifndef CONQUEROR_YTCOVER_H
#define CONQUEROR_YTCOVER_H

#include "covers.h"

#define YT_ID 12   /* 11 characters and the NUL */

/* ---- the rules (no network, no files) ---- */

/* The ID that yt-dlp writes at the end of a name: "Title [dQw4w9WgXcQ].mp3". */
bool ytcover_id(const char *name, char id[YT_ID]);
/* The ID in an address of YouTube in a text (a comment tag). */
bool ytcover_id_link(const char *text, char id[YT_ID]);

typedef struct YtFacts {
    char id[YT_ID];
    bool album;                          /* YouTube made the upload for a track of an album: artist, track and album are true */
    double length;                       /* seconds */
    int year;                            /* of the release, 0: not known */
    char title[COVERS_TEXT], channel[COVERS_TEXT], artist[COVERS_TEXT], track[COVERS_TEXT], release[COVERS_TEXT];
    char picture[300];                   /* the address of the largest JPEG, or "" */
    char words[24];                      /* the language of the subtitles that a person made, in the language of the upload. "-": none, "": not known */
} YtFacts;

/* The search for the album track of a song. False: not enough is known, or the song is a changed version. */
bool ytcover_search(const CoverSong *s, char *url, size_t cap);
/* The results whose title is the title of the song, the best first: the count, or -1 when this is not an answer of a search. */
int ytcover_pick(const char *json, size_t len, const CoverSong *s, char ids[][YT_ID], int max);
bool ytcover_read(const char *json, size_t len, YtFacts *out);
/* The upload is the album track of this song. */
bool ytcover_proof(const CoverSong *s, const YtFacts *f);
bool ytcover_length(double song, double upload);      /* both are known and agree */
/* The artist and the title of the song in an upload. False: its title tells none. */
bool ytcover_names(const YtFacts *f, char artist[COVERS_TEXT], char title[COVERS_TEXT]);
void ytcover_channel(char *name);                     /* "Mira Vale - Topic", "MiraValeVEVO": without the end that is no name */

typedef enum YtSquare { YT_NO_SQUARE, YT_COVER, YT_CENTRE } YtSquare;   /* CENTRE: a part of a picture, not a cover */
YtSquare ytcover_square(const unsigned char *rgba, int w, int h, int *x, int *y, int *side);

/* ---- YouTube ---- */

typedef enum YtAnswer {
    YT_FOUND,
    YT_NONE,       /* YouTube answered: nothing for this song */
    YT_LATER,      /* no yt-dlp, no network, a pause or the limit of the day */
    YT_STOPPED,
} YtAnswer;

bool ytcover_ready(void);     /* yt-dlp is there */
/* The data of one upload, from the cache or from YouTube. */
YtAnswer ytcover_facts(const char *id, YtFacts *out, bool (*stop)(void *ctx), void *ctx);
/* The cover of a song becomes k-<hash>.jpg. id: of the file, or "". s: with an artist and a title for a search, or NULL. */
YtAnswer ytcover_find(const char *id, double length, const CoverSong *s, uint64_t *hash, bool (*stop)(void *ctx), void *ctx);
/* The album track of a song, through a search. YT_FOUND only for a sure match (ytcover_proof). */
YtAnswer ytcover_upload(const CoverSong *s, YtFacts *out, bool (*stop)(void *ctx), void *ctx);
/* The subtitles of an upload that a person made, as WebVTT for free(). Automatic captions and translations do not count: YT_NONE. folder: for
 * a file that goes at once. */
YtAnswer ytcover_words(const char *id, const wchar_t *folder, char **vtt, bool (*stop)(void *ctx), void *ctx);
/* What y-<hash>.txt tells about a cover. */
CoversSource ytcover_source(uint64_t hash);
/* k-<hash>.jpg is from a music database now. */
void ytcover_forget(uint64_t hash);
/* The cover is wrong: it goes, and no search on YouTube finds it again. False: it is not from YouTube. */
bool ytcover_reject(uint64_t hash);

#endif
