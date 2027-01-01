/* pcapps.c: plat_pcapps.h for systems where the pages Windows, Apps and Startup of the Clean screen do not show. */
#include "../plat_pcapps.h"

PcApp *plat_pc_apps(int *n) { *n = 0; return NULL; }
bool plat_pc_name_there(const char *name) { (void)name; return true; }
bool plat_pc_app_there(const char *id) { (void)id; return false; }
uint64_t plat_pc_folder_bytes(const char *folder, PlatAtomic *stop) { (void)folder; (void)stop; return 0; }
uint64_t plat_pc_update_bytes(PlatAtomic *stop) { (void)stop; return 0; }
PlatProc *plat_pc_uninstall(const PcApp *a, void *owner, uint32_t *err) { (void)a; (void)owner; if (err) *err = PLAT_ERR_NOT_SUPPORTED; return NULL; }
PcStart *plat_pc_starts(int *n) { *n = 0; return NULL; }
uint32_t plat_pc_start_set(const PcStart *s, bool on) { (void)s; (void)on; return PLAT_ERR_NOT_SUPPORTED; }
PcDisk *plat_pc_disks(int *n) { *n = 0; return NULL; }
void plat_pc_app_uses(void (*each)(void *user, const char *name, int64_t when), void *user) { (void)each; (void)user; }
