/* perms.c: the permission bits of plat_apps.h. Windows files have access lists and no such bits. */
#include "win.h"

#include "../plat_apps.h"

bool plat_perms_get(const PlatChar *path, PlatPerms *out) { (void)path; memset(out, 0, sizeof *out); return false; }
bool plat_perms_set(const PlatChar *path, uint32_t mode, uint32_t mask, bool deep) { (void)path; (void)mode; (void)mask; (void)deep; return false; }
