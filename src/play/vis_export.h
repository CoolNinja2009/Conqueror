/* A single song at the time the user opens Export. No mpv or GPU handles cross the process boundary. */
#ifndef PLAY_VIS_EXPORT_H
#define PLAY_VIS_EXPORT_H

#include "vis_opts.h"
#include "vis_script.h"
#include "vis_swarm.h"

enum { VIS_COVER_MAX = 512, VIS_FILE_CAP = 4096 };
typedef struct VisExport {
    VisOpts opt;
    wchar_t file[VIS_FILE_CAP];
    int stream, quality;
    double duration;
    bool animations, cpu_only;
    char title[512], artist[1024], backgrounds[4][1024];
    char script[VIS_SCRIPT_MAX + 1], script_file[400], script_values[VIS_SCRIPT_VALUES];   /* the style Custom */
    int script_len;
    VisSwarmCopy swarm;           /* the style Swarm */
    int width, height;
    unsigned char rgba[VIS_COVER_MAX * VIS_COVER_MAX * 4];
} VisExport;

bool vis_export_snapshot(VisExport *job);
bool vis_export_open(void);
bool vis_export_menu(void);
bool vis_export_busy(void);
void vis_export_frame(bool menu_open);
void vis_export_cancel(void);
int  vis_export_worker(const char *input, const char *output);

#endif
