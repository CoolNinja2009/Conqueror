#ifndef CONQUEROR_CLIPBOARD_FILES_H
#define CONQUEROR_CLIPBOARD_FILES_H

#include <stdbool.h>
#include <stdint.h>
#include <wchar.h>

typedef struct ClipboardFiles ClipboardFiles;
typedef struct PlatClipData PlatClipData;   /* plat/plat_clip.h: an IDataObject on Windows */

bool clipboard_has_virtual_files(void);
ClipboardFiles *clipboard_stage_files(PlatClipData *source, void (*wake)(void));
ClipboardFiles *clipboard_stage_paste(void (*wake)(void));
bool clipboard_stage_done(ClipboardFiles *job, uint32_t *error);
void clipboard_stage_cancel(ClipboardFiles *job);
const wchar_t *const *clipboard_stage_paths(ClipboardFiles *job, int *count);
void clipboard_stage_free(ClipboardFiles *job);

#endif
