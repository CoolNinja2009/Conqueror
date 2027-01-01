/* vis_custom.h: draws the visualisers of the user (vis_script.h). */
#ifndef CONQUEROR_VIS_CUSTOM_H
#define CONQUEROR_VIS_CUSTOM_H

#include "vis_draw.h"
#include "vis_script.h"

/* The frame of f->script. False after an error of the file (vis_script_error) or when f->script is NULL: then it draws nothing. */
bool vis_custom_draw(const VisFrame *f);
bool vis_custom_available(void);       /* false after this PC could not make a canvas or a shader */
void vis_custom_restart(void);         /* a new file: no trail of the last one */
void vis_custom_free(void);

#endif
