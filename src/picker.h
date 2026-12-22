/* One picker request per process. Paths stay wide until display or the UTF-8 result stream. */
#pragma once
#include "app.h"
#include "plat/plat_shell.h"

typedef enum { PICK_NONE, PICK_OPEN, PICK_MANY, PICK_FOLDER, PICK_SAVE } PickMode;
typedef struct {
    PickMode mode;
    wchar_t dir[ADDR_MAX], ext[256], pattern[512], wildcard[512], replace[ADDR_MAX];
    char title[512], name[ADDR_MAX * 3], type[1536];
    const char *error;
    bool all, edited, done;
    int result;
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
int picker_result(void);
bool picker_enabled(void);
bool picker_one(const wchar_t *initial, bool folders, const wchar_t *title,
                const PlatFileType *types, int type_count, wchar_t *path, int cap);
int picker_run(const wchar_t *mode, const wchar_t *initial, const wchar_t *title,
               const wchar_t *pattern, wchar_t ***out);
