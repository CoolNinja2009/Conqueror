/* vis_face.h: the pictures that the user chooses for the backgrounds of the Phonk style.
 *
 * Conqueror has no picture of its own for this. Without a picture, vis_skull.glsl draws the background. The face (Grin and
 * its colours) has two places: one for a tall window and one for a wide window. The shape of a picture decides its place.
 * When one place is empty, the picture of the other place shows. Each other background has one place. Its picture has the
 * disc in the middle: 0.515 of the height from the top, with a radius of 0.1068 of the height. The two
 * walls of skulls show their picture only in a tall window. Only the paths are saved
 * (visualizer-face.txt in the state folder). */
#ifndef CONQUEROR_VIS_FACE_H
#define CONQUEROR_VIS_FACE_H

#include "bare.h"

typedef enum VisPlace {   /* the backgrounds that can be a picture */
    VIS_PLACE_NONE = -1,
    VIS_PLACE_FACE,       /* and the next number: the face in a wide window */
    VIS_PLACE_FACE_WIDE,
    VIS_PLACE_FIGURE,
    VIS_PLACE_SKULLS,
    VIS_PLACE_PILE,
    VIS_PLACE_COUNT
} VisPlace;

/* Call it for each frame. The picture for a window of this size (pixels), or 0. *wait: it loads now. */
BareImage   vis_face_picture(VisPlace place, float width, float height, bool *wait);
/* The same for one file that is not saved (vis_demo). */
BareImage   vis_face_load(const char *path, float height, bool *wait);
/* False: the file is not a picture, or the choice cannot be saved. */
bool        vis_face_choose(VisPlace place, const char *path);
void        vis_face_remove(VisPlace place);
/* The file name of a picture, or "". */
const char *vis_face_name(VisPlace place);

#endif
