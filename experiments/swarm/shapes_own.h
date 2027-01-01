/* shapes_own.h: the shapes of the user, from files in one folder: 3D models (.obj, .stl), points (.xyz, .csv), pictures (.png, .jpg), and words.txt with one
 * shape for each line. They are the last group of shapes.h ("My shapes"). Pure C: the caller reads the files and gives the pixels. */
#ifndef SWARM_SHAPES_OWN_H
#define SWARM_SHAPES_OWN_H

#include "shapes.h"

enum { OWN_SHAPES = 300 };
typedef enum OwnKind { OWN_NONE, OWN_OBJ, OWN_STL, OWN_POINTS, OWN_PICTURE, OWN_WORDS } OwnKind;

OwnKind own_kind(const char *file);               /* from the extension */
void own_clear(void);                             /* no worker can make a shape now */
/* A shape from the bytes of a file. Its points are made here. false: no points in it, or no room. The name is the file name without the extension. */
bool own_add(const char *file, const void *data, size_t size);
/* A shape from pixels: bright pixels give points, and brighter ones stand out. `cover`: one byte for each pixel. */
bool own_add_pixels(const char *name, const unsigned char *cover, int w, int h, float deep);
int  own_count(void);
const char *own_name(int i);
void own_make(Kit *k, int i);

#endif
