/* ui_hashes.h: the Hashes sheet: the MD5, SHA-1 and SHA-256 of a file, with progress, Cancel, Copy and the check of
 * a pasted hash (docs/plans/m14-git-terminal.md, section 4). The work is in hashes.c. The command :hash opens it. */
#ifndef CONQUEROR_UI_HASHES_H
#define CONQUEROR_UI_HASHES_H

#include <stdbool.h>
#include <wchar.h>

/* Opens the sheet for a file. False (with a toast) when path is NULL, a folder or not found. Called by ui_cmd_run. */
bool ui_hashes_run(const wchar_t *path);
bool ui_hashes_open(void);
void ui_hashes_sheet(void);
/* Stops the job (Conqueror closes). */
void ui_hashes_quit(void);

#endif
