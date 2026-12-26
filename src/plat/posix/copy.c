/* copy.c: the fast copy engine is only on Windows (plat_copy.h). Here plat_fileop_run copies the files. */
#include "posix.h"
#include "../plat_copy.h"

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
