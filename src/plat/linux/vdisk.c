/* vdisk.c: attach and detach of disk images as loop devices through UDisks2 (plat_vdisk.h). udisksctl comes with UDisks2, and polkit permits a
 * loop device to the user of the screen. */
#include "desktop.h"

#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "../plat_sync.h"
#include "../plat_vdisk.h"

static bool ends(const char *s, const char *e) {
    size_t n = strlen(s), k = strlen(e);
    return n > k && !strcasecmp(s + n - k, e);
}
bool plat_vdisk_can(const PlatChar *path, bool *rights) {
    char *p = px_u8(path);
    bool ok = p && (ends(p, ".iso") || ends(p, ".img") || ends(p, ".raw"));      /* a loop device knows no VHD */
    if (rights) *rights = false;
    free(p);
    return ok;
}
const char *plat_vdisk_code(PlatVdiskEnd e) {
    static const char *const code[] = { NULL, "format", "denied", "in_use", "attached", "not_attached", "io" };
    return code[e];
}

static bool program(char *out) { return px_find_program("udisksctl", out, PATH_MAX) != 0; }
static int run(char *prog, const char *verb, const char *opt, const char *what, const char *more, char **out) {
    char *v[] = { prog, (char *)(uintptr_t)verb, (char *)"--no-user-interaction", (char *)(uintptr_t)opt, (char *)(uintptr_t)what, (char *)(uintptr_t)more, NULL };
    return px_run(v, out, 60000);
}
/* The loop device of a file, "loop3". */
static bool loop_of(const char *path, char *name, size_t cap) {
    char full[PATH_MAX], file[96], have[PATH_MAX + 2];
    if (!realpath(path, full)) return false;
    for (int i = 0; i < 256; i++) {
        snprintf(file, sizeof file, "/sys/block/loop%d/loop/backing_file", i);
        FILE *f = fopen(file, "r");
        if (!f) continue;
        bool same = fgets(have, sizeof have, f) != NULL;
        fclose(f);
        if (!same) continue;
        have[strcspn(have, "\n")] = 0;
        if (!strcmp(have, full)) { snprintf(name, cap, "loop%d", i); return true; }
    }
    return false;
}
/* The block devices of a loop device: itself and its partitions. */
static int parts_of(const char *loop, char dev[][40], int most) {
    char dir[120];
    struct stat s;
    int n = 0;
    for (int i = 0; i < 64 && n < most; i++) {
        if (i) snprintf(dir, sizeof dir, "/sys/block/%s/%sp%d", loop, loop, i); else snprintf(dir, sizeof dir, "/sys/block/%s", loop);
        if (stat(dir, &s)) continue;
        if (i) snprintf(dev[n++], 40, "/dev/%sp%d", loop, i); else snprintf(dev[n++], 40, "/dev/%s", loop);
    }
    return n;
}

PlatVdiskEnd plat_vdisk_attach(const PlatChar *path, char *mount, size_t cap, uint32_t *err) {
    char prog[PATH_MAX], loop[32], dev[64][40], *p = px_u8(path);
    struct stat s;
    PlatVdiskEnd r = PLAT_VDISK_FAILED;
    if (mount && cap) mount[0] = 0;
    if (err) *err = PLAT_ERR_NOT_SUPPORTED;
    if (!p || p[0] != '/' || stat(p, &s) || !S_ISREG(s.st_mode) || !plat_vdisk_can(path, NULL)) r = PLAT_VDISK_BAD;
    else if (loop_of(p, loop, sizeof loop)) r = PLAT_VDISK_THERE;
    else if (program(prog)) {
        /* read only: an image that the user keeps does not change when a program looks at it */
        if (run(prog, "loop-setup", "-f", p, "--read-only", NULL) || !loop_of(p, loop, sizeof loop)) { if (err) *err = PLAT_ERR_ACCESS_DENIED; }
        else {
            r = PLAT_VDISK_OK;
            for (int t = 0; mount && t < 10 && !mount[0]; t++) {      /* the partitions come a moment later */
                int n = parts_of(loop, dev, 64);
                for (int i = 0; i < n && !mount[0]; i++) {
                    char *out = NULL, *at;
                    if (!run(prog, "mount", "-b", dev[i], NULL, &out) && out && (at = strstr(out, " at ")) != NULL) {
                        at += 4;
                        size_t k = strcspn(at, "\n");
                        if (k && at[k - 1] == '.') k--;
                        snprintf(mount, cap, "%.*s", (int)k, at);
                    }
                    free(out);
                }
                if (!mount[0]) plat_sleep(150);
            }
        }
    }
    free(p);
    return r;
}
PlatVdiskEnd plat_vdisk_detach(const PlatChar *path, uint32_t *err) {
    char prog[PATH_MAX], loop[32], dev[64][40], *p = px_u8(path);
    PlatVdiskEnd r = PLAT_VDISK_FAILED;
    if (err) *err = PLAT_ERR_NOT_SUPPORTED;
    if (!p) r = PLAT_VDISK_BAD;
    else if (!loop_of(p, loop, sizeof loop)) r = PLAT_VDISK_NOT_THERE;
    else if (program(prog)) {
        int n = parts_of(loop, dev, 64);
        r = PLAT_VDISK_OK;
        for (int i = n - 1; i >= 0 && r == PLAT_VDISK_OK; i--) {
            char *out = NULL;
            char *v[] = { (char *)"/usr/bin/findmnt", (char *)"-n", (char *)"-o", (char *)"TARGET", (char *)"-S", dev[i], NULL };
            bool on = !px_run(v, &out, 5000) && out && out[0];
            free(out);
            if (on && run(prog, "unmount", "-b", dev[i], NULL, NULL)) r = PLAT_VDISK_IN_USE;
        }
        snprintf(dev[0], sizeof dev[0], "/dev/%s", loop);
        if (r == PLAT_VDISK_OK && run(prog, "loop-delete", "-b", dev[0], NULL, NULL)) r = PLAT_VDISK_IN_USE;
    }
    free(p);
    return r;
}
