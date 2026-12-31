/* vis_face.h: the pictures for the backgrounds of the Phonk style.
 *
 * The built-in pictures are in the folder "visualizer" next to the player (res/visualizer). The user can choose a different one
 * for each place, or none. Without a picture, vis_skull.glsl draws the background. The face (Grin and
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
/* The paths in order of preference. Up to two shapes each for the user's picture and the built-in one. */
int         vis_face_paths(VisPlace place, bool wide, const char *paths[4]);
/* The same for one file that is not saved (vis_demo). */
BareImage   vis_face_load(const char *path, float height, bool *wait);
/* False: the file is not a picture, or the choice cannot be saved. */
bool        vis_face_choose(VisPlace place, const char *path);
/* Removes the picture of the user, and the built-in one shows again. Without one, removes the built-in picture. */
void        vis_face_remove(VisPlace place);
/* The file name of the picture that the user chose, or "". */
const char *vis_face_name(VisPlace place);

typedef enum VisBuiltIn { VIS_BUILT_NONE, VIS_BUILT_ON, VIS_BUILT_OFF } VisBuiltIn;   /* not there, shows, the user removed it */
/* The state of the built-in picture when the user has no own picture for this place. */
VisBuiltIn  vis_face_built(VisPlace place);
void        vis_face_use_built(VisPlace place);

/* Removes only the tall or only the wide picture of a face. */
void        vis_face_remove_one(VisPlace place);

#endif
