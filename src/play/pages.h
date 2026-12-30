/* pages.h: the pages of the side panel except the queue: Lyrics and Sound, and for videos Picture and Subtitles. */
#ifndef PLAY_PAGES_H
#define PLAY_PAGES_H

void lyrics_page(void);
void sound_page(void);
void picture_page(void);
void subs_page(void);
void pages_frame(void);      /* each frame: the words of a new song */
void pages_ask_words(void);  /* the words of the song that plays can be different now */
void pages_init(void);       /* the kept choices of the subtitles */

#endif
