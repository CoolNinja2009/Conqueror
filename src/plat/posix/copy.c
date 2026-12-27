/* copy.c: the fast copy engine is only on Windows (plat_copy.h). Here plat_fileop_run copies the files. */
#include "posix.h"
#include "../plat_copy.h"
#include "../plat_fileop.h"

bool plat_copy_available(void) { return false; }
int  plat_copy_seeks(const PlatChar *root) { (void)root; return -1; }
bool plat_copy_target_ok(const PlatChar *root) { (void)root; return false; }

uint32_t plat_copy_file(const PlatChar *from, const PlatChar *to, PlatCopyStep step, void *user) {
    (void)from; (void)to; (void)step; (void)user;
    return PLAT_ERR_NOT_SUPPORTED;
}

uint32_t plat_copy_folder(const PlatChar *to, uint32_t attrs) { (void)to; (void)attrs; return PLAT_ERR_NOT_SUPPORTED; }
void plat_copy_tell(const PlatChar *made, bool folder) { (void)made; (void)folder; }

PlatCopyNotes *plat_copy_notes_open(const PlatChar *dir) { (void)dir; return NULL; }
void plat_copy_note(PlatCopyNotes *n, int lane, const PlatChar *from, const PlatChar *to) { (void)n; (void)lane; (void)from; (void)to; }
void plat_copy_notes_close(PlatCopyNotes *n) { (void)n; }
int  plat_copy_notes_clean(const PlatChar *dir) { (void)dir; return 0; }

/* The Recycle Bin and the moves of Linux need no second way: plat_fileop_run already renames. */
PlatBin *plat_bin_open(const PlatChar *root) { (void)root; return NULL; }
bool     plat_bin_fits(const PlatBin *b, uint64_t bytes) { (void)b; (void)bytes; return false; }
bool     plat_bin_leaves(const PlatChar *dir, bool below) { (void)dir; (void)below; return true; }
uint32_t plat_bin_put(PlatBin *b, const PlatChar *path, uint64_t size, bool folder, PlatChar *now, int cap) {
    (void)b; (void)path; (void)size; (void)folder; (void)now; (void)cap;
    return PLAT_ERR_NOT_SUPPORTED;
}
void plat_bin_close(PlatBin *b) { (void)b; }
bool plat_move_same_access(const PlatChar *from_dir, const PlatChar *to_dir) { (void)from_dir; (void)to_dir; return true; }
void plat_move_tell(const PlatChar *from, const PlatChar *to, bool folder) { (void)from; (void)to; (void)folder; }
