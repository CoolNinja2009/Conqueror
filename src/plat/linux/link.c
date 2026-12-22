/* link.c: shortcuts (plat_link.h). A shortcut is a symbolic link to the full path of the item. */
#include "linux.h"

#include "../plat_link.h"
#include "../plat_shell.h"

uint32_t plat_link_create(const PlatChar *lnk, const PlatChar *target) {
    PxPath l, t;
    uint32_t e = 0;
    if (!px_path(&l, lnk)) return plat_last_error();
    if (!px_path(&t, target)) { px_path_free(&l); return plat_last_error(); }
    if (symlink(t.s, l.s)) e = px_err_of(errno);
    px_path_free(&l);
    px_path_free(&t);
    return e;
}

uint32_t plat_link_hard(const PlatChar *name, const PlatChar *existing) {
    PxPath n, x;
    uint32_t e = 0;
    if (!px_path(&n, name)) return plat_last_error();
    if (!px_path(&x, existing)) { px_path_free(&n); return plat_last_error(); }
    if (link(x.s, n.s)) e = px_err_of(errno);
    px_path_free(&n);
    px_path_free(&x);
    return e;
}

bool plat_shell_link_target(const PlatChar *lnk, PlatChar *out, int cap) {
    PxPath l;
    char b[PATH_MAX];
    if (cap > 0) out[0] = 0;
    if (!px_path(&l, lnk)) return false;
    ssize_t n = readlink(l.s, b, sizeof b - 1);
    if (n < 0) px_errno();
    px_path_free(&l);
    if (n <= 0) return false;
    b[n] = 0;
    return px_wide_into(out, cap, b) > 0;
}
