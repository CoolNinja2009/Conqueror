/* vis_list.h: the visualisers of the style Custom (docs/plans/m34-visualizer-framework.md): the built-in ones and the files of the user in the folder
 * "visualizers" of the state folder. It keeps the choice and the settings in player-visualizers.conf, and reads a file again after each save. */
#ifndef PLAY_VIS_LIST_H
#define PLAY_VIS_LIST_H

#include "vis_script.h"

/* Before each frame of the style Custom: loads the chosen visualiser, and looks for a new version of its file. */
void vis_list_step(void);
VisScript  *vis_list_script(void);     /* NULL: it cannot be used (vis_list_error) */
const char *vis_list_name(void);       /* "Halo" */
const char *vis_list_error(void);      /* "" when there is none */

/* The text and the settings, for the export. text has VIS_SCRIPT_MAX + 1 bytes, values has VIS_SCRIPT_VALUES. Returns the length, 0: none. */
size_t vis_list_copy(char *text, char *file, size_t cap, char *values);

void vis_list_rows(void);              /* the rows of Options > Visualizer */
void vis_list_free(void);

/* ConquerorPlayer --check-visualizer <file>: writes the result to standard output. 0: no error, 1: an error, 2: no such file. */
int  vis_list_check(const wchar_t *path);

#endif
