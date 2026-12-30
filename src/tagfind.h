/* tagfind.h: the rules that decide which entry of a music database is a song, and what its tags should be.
 *
 * Pure: no network, no files. tagjob.c asks the databases and writes the tags. A wrong tag is worse than no tag, so a match is strong only
 * when artist and title are equal and the length or the album agrees too. Words such as "live" or "remix" must be the same on both sides. */
#ifndef CONQUEROR_TAGFIND_H
#define CONQUEROR_TAGFIND_H

#include <stdbool.h>
#include <stddef.h>

typedef struct TagSet {
    char title[256], artist[256], album[256], album_artist[256], genre[128];   /* UTF-8 */
    int year, track;                                                           /* 0: none */
    unsigned unread;    /* TAG_...: the file has a value that is too long for here, or that cannot be read. It must stay */
} TagSet;

enum { TAG_TITLE = 1, TAG_ARTIST = 2, TAG_ALBUM = 4, TAG_ALBUM_ARTIST = 8, TAG_YEAR = 16, TAG_TRACK = 32, TAG_GENRE = 64, TAG_FIELDS = 7, TAG_ALL = 127 };

typedef struct TagWant {
    TagSet have;        /* of the file */
    double length;      /* seconds, 0: not known */
} TagWant;

typedef enum TagSource { TAG_ITUNES, TAG_MUSICBRAINZ, TAG_YOUTUBE, TAG_ACOUSTID } TagSource;   /* YOUTUBE: the video that the file comes from. ACOUSTID: its sound */
typedef enum TagKind { TAG_KIND_ALBUM, TAG_KIND_SINGLE, TAG_KIND_OTHER } TagKind;   /* OTHER: a compilation, a concert, a soundtrack */

typedef struct TagHit {
    TagSet tags;
    double length;
    TagSource source;
    TagKind kind;
    long long album_id;         /* of iTunes: its other songs come with one request */
    char picture[300];          /* the address of the front cover, or "" */
} TagHit;

typedef enum TagMatch { TAG_NONE, TAG_WEAK, TAG_STRONG } TagMatch;

/* Fills the empty title and artist from the name of the file ("Artist - Title.mp3"). True when the title comes from the name. */
bool tagfind_from_name(TagWant *w, const char *path);
/* The tags and the name of a file tell nothing: no artist, and a title such as "Track 03" or "AUD-20240113-WA0007". have: the tags only. */
bool tagfind_useless(const TagSet *have, const char *path);
/* The request for a song. False when there is not enough to ask for. */
bool tagfind_url(TagSource s, const TagWant *w, char *url, size_t cap);
bool tagfind_url_album(long long album_id, char *url, size_t cap);     /* all songs of an album of iTunes */
/* The songs in an answer: the count (0 to max), or -1 when it is no valid answer. */
int  tagfind_read(TagSource s, const char *json, size_t len, TagHit *out, int max);

TagMatch tagfind_match(const TagWant *w, const TagHit *h);

/* The album that most songs of a folder are on. hits: of all songs, song[i] tells whose hit it is. False when no album has two songs and half
 * of the folder. */
bool tagfind_vote(const TagWant *wants, int songs, const TagHit *hits, const int *song, int n, char *album, size_t cap);

typedef struct TagPick {
    TagMatch match;
    TagSource source;
    TagSet tags;
    unsigned sure;              /* the fields that the databases agree on */
    long long album_id;
    char picture[300];
} TagPick;

/* The best hit of a song. album: the album of the folder (tagfind_vote), or "". */
void tagfind_choose(const TagWant *w, const TagHit *hits, int n, const char *album, TagPick *out);

/* The fields that change. replace: also fields that have a different value now; else empty ones only. */
unsigned tagfind_changes(const TagSet *have, const TagPick *pick, bool replace);
/* The text of one field ("" when empty). */
const char *tagfind_text(const TagSet *t, unsigned field, char number[16]);
bool tagfind_same(const char *a, const char *b);        /* the same name: case, accents and signs do not count */

#endif
