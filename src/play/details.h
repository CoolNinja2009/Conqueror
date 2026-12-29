/* details.h: the sheet "Song details": what the music databases know about the songs, what would change, and the write. */
#ifndef PLAY_DETAILS_H
#define PLAY_DETAILS_H

#include "bare.h"
#include "plist.h"

void details_open(const PlistItem *items, int n);
bool details_is_open(void);
void details_frame(void);           /* each frame, also when it is closed: a write can go on */
void details_sheet(BareVec2 size);

#endif
