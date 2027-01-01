/* One picker request per process. Paths stay wide until display or the UTF-8 result stream. */
#pragma once
#include "app.h"
#include "pickmsg.h"
#include "plat/plat_shell.h"

typedef enum { PICK_NONE, PICK_OPEN, PICK_MANY, PICK_FOLDER, PICK_SAVE } PickMode;
typedef struct {
    PickMode mode;
    wchar_t dir[ADDR_MAX], ext[256], pattern[8192], wildcard[512], replace[ADDR_MAX];
    char title[512], name[ADDR_MAX * 3], type[1536];
    const char *error;
    bool all, edited, done;
    char made[NAME_MAX_U8];          /* the folder that the user made last, in the listing made_nav */
    unsigned made_nav;
    int result;
    uint32_t options;              /* PO_ values: what the caller asked for */
    bool pipe, waiting;            /* another app asks (pickpipe.c); waiting: the app decides about the result */
    PickRequest req;               /* pipe: the request, with the changes of the app */
} Picker;

extern Picker picker;
static inline bool picker_active(void) { return picker.mode != PICK_NONE; }
static inline bool picker_filtering(void) {
    return picker.mode == PICK_FOLDER || picker.wildcard[0] || (!picker.all && picker.pattern[0]);
}
bool picker_parse(void);
bool picker_visible(const FsEntry *e);
const char *picker_title(void);
void picker_start(void);
void picker_frame(void);
void picker_activate(Tab *t, const FsEntry *e);
void picker_accept(Tab *t);
void picker_made(Tab *t, const char *name);   /* New folder made this folder */
bool picker_fresh(Tab *t);                    /* that folder is the selection, or will be when the list shows it */
int picker_result(void);
/* The end of a pick: the paths go to the caller. For another app, its answer decides if the picker closes. */
void picker_commit(Tab *t, wchar_t *const *paths, int n);
void picker_replace(Tab *t);       /* the user or the app allowed the file in picker.replace */
void picker_set_type(Tab *t, int index);   /* pipe: a type of the list, from 1 */

/* ui_pickboard.c: the board of the Open dialog, for what the user pastes or drops. Open gives its files first. */
bool picker_board_on(void);                    /* this dialog has the board */
int  picker_board_count(void);
const wchar_t *picker_board_path(int i);
void picker_board_name(char *out, int cap);    /* for the name field */
void picker_board_paste(Tab *t);               /* the copied files, or paths as text */
void picker_board_files(Tab *t, const wchar_t *const *paths, int n);
void picker_board_data(struct PlatClipData *data);   /* a drop of files without a path */
void picker_board_clear(void);
void picker_board_end(void);                   /* at the end: attachments that the app did not get are deleted */
void picker_board_draw(Tab *t);
void ui_dnd_board_zone(BareId id, BareRect r);   /* ui_dnd.c: a drop goes to the board */

/* pickpipe.c: the request of another app through ConquerorDialog.dll (docs/notes/dialog-protocol.md). */
bool picker_pipe_begin(const wchar_t *name);   /* before the window: waits for the app and reads its request */
void picker_pipe_window(void);                 /* after the window: its owner, its place and its size */
void picker_pipe_frame(Tab *t);                /* each frame, before the UI: messages and events */
void picker_pipe_accept(Tab *t, wchar_t *const *paths, int n);
void picker_pipe_overwrite(Tab *t, const wchar_t *path);
void picker_pipe_type(void);
void picker_pipe_control(const char *event, uint32_t ctl, int64_t item, bool on);
void picker_pipe_text(void);                   /* the name or an edit box changed */
void picker_pipe_end(void);                    /* after the last frame, before the window goes */
bool picker_enabled(void);
bool picker_one(const wchar_t *initial, bool folders, const wchar_t *title,
                const PlatFileType *types, int type_count, wchar_t *path, int cap);
int picker_run(const wchar_t *mode, const wchar_t *initial, const wchar_t *title,
               const wchar_t *pattern, wchar_t ***out);
