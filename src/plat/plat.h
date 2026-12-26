/* plat.h: Conqueror's platform layer, all of it (see plat_base.h for the rules).
 *
 * The base:     plat_base.h (errors, helpers), plat_sync.h, plat_time.h, plat_text.h, plat_file.h, plat_proc.h.
 * Subsystems:   each has its own header in src/plat/ (the folder watcher, file operations, the Recycle Bin, the
 *               clipboard, drag and drop, shell actions and menus, thumbnails, windows, ...). Include the header
 *               of the subsystem that a file uses. */
#ifndef CONQUEROR_PLAT_H
#define CONQUEROR_PLAT_H

#include "plat_base.h"
#include "plat_sync.h"
#include "plat_time.h"
#include "plat_text.h"
#include "plat_file.h"
#include "plat_proc.h"
#include "plat_spare.h"

#endif
