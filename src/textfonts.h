/* textfonts.h: the fonts for text that Inter, the built-in font of Bare, cannot draw. Conqueror and Conqueror Player use it. */
#ifndef CONQUEROR_TEXTFONTS_H
#define CONQUEROR_TEXTFONTS_H

/* Call it one time, after bare_window. It only finds the names of the files: a file is read when the first character comes
 * that no font before it has. */
void textfonts_add(void);

#endif
