/* vis_face.h: the picture that the user chooses for the face presets of the Phonk style (Grin and its colours).
 *
 * Conqueror has no picture of its own for this. Without a picture, vis_skull.glsl draws a face. There are two places: one
 * for a tall window and one for a wide window. The shape of a picture decides its place. When one place is empty, the
 * picture of the other place shows. Only the paths are saved (visualizer-face.txt in the state folder). */
#ifndef CONQUEROR_VIS_FACE_H
#define CONQUEROR_VIS_FACE_H

#include "bare.h"

/* Call it for each frame. The picture for a window of this size (pixels), or 0. *wait: it loads now. */
BareImage   vis_face_picture(float width, float height, bool *wait);
/* The same for one file that is not saved (vis_demo). */
BareImage   vis_face_load(const char *path, float height, bool *wait);
/* False: the file is not a picture, or the choice cannot be saved. */
bool        vis_face_choose(const char *path);
void        vis_face_remove(void);
/* The file name of a picture, or "" (wide: the place for a wide window). */
const char *vis_face_name(bool wide);

#endif
